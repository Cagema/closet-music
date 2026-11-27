// -----------------------------------------------------------------------------
// dsp_test.cpp — standalone sanity/accuracy test for native/hook/dsp.hpp.
//
// Build (MSVC):
//   cl /nologo /std:c++17 /EHsc /O2 native/hook/dsp_test.cpp /Fe:native/hook/dsp_test.exe
//
// Exercises the StreamRoomDsp port with a 2-second, 48 kHz stereo test signal
// (tones + impulses) processed in 480-frame blocks, and verifies:
//   * no NaN / Inf / clipping
//   * attenuation of the "through the wall" path (broadband + 6 kHz band)
//   * K-weighted source loudness (last_src_lufs) and LUFS matching
//   * limiter behaviour with a hot input
//   * bypass, mono input, silence, preset switching and impulse decay
//
// Exits with 0 on success, 1 if any check fails.
// -----------------------------------------------------------------------------

#include "dsp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kFs = 48000;
constexpr int kChannels = 2;
constexpr int kFrames = 2 * kFs;
constexpr int kBlock = 480;

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [FAIL] %s\n", what.c_str());
    }
}

bool all_finite(const std::vector<float>& v) {
    for (float x : v) {
        if (!std::isfinite(x)) return false;
    }
    return true;
}

float peak_abs(const std::vector<float>& v) {
    float p = 0.0f;
    for (float x : v) p = std::max(p, std::abs(x));
    return p;
}

double rms_dbfs(const std::vector<float>& v, int start_frame, int end_frame,
                int channels = kChannels) {
    double sum = 0.0;
    int count = 0;
    for (int i = start_frame; i < end_frame; ++i) {
        for (int c = 0; c < channels; ++c) {
            const double x = v[static_cast<size_t>(i) * channels + c];
            sum += x * x;
            ++count;
        }
    }
    if (count == 0 || sum <= 0.0) return -200.0;
    return 10.0 * std::log10(sum / count);
}

// Hann-windowed quadrature detection of a single tone (amplitude estimate).
double tone_amplitude(const std::vector<float>& v, int start_frame, int end_frame,
                      double freq_hz) {
    const int count = end_frame - start_frame;
    if (count <= 1) return 0.0;
    double sum_c = 0.0;
    double sum_s = 0.0;
    double sum_w = 0.0;
    for (int i = 0; i < count; ++i) {
        const int n = start_frame + i;
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / (count - 1));
        const double ph = 2.0 * kPi * freq_hz * n / kFs;
        const double x = v[static_cast<size_t>(n) * kChannels]; // left channel
        sum_c += w * x * std::cos(ph);
        sum_s += w * x * std::sin(ph);
        sum_w += w;
    }
    return 2.0 * std::sqrt(sum_c * sum_c + sum_s * sum_s) / sum_w;
}

// ---------------------------------------------------------------------------
// Independent K-weighting reference (same coefficients as app/loudness.py).
// ---------------------------------------------------------------------------
struct Bq {
    double b0, b1, b2, a1, a2;
};

Bq k_shelf_bq(double fs) {
    const double f0 = 1681.974450955533;
    const double gain_db = 3.999843853973347;
    const double q = 0.7071752369554196;
    const double a = std::pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * kPi * f0 / fs;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double cw = std::cos(w0);
    const double sq = 2.0 * std::sqrt(a) * alpha;
    const double b0 = a * ((a + 1.0) + (a - 1.0) * cw + sq);
    const double b1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cw);
    const double b2 = a * ((a + 1.0) + (a - 1.0) * cw - sq);
    const double a0 = (a + 1.0) - (a - 1.0) * cw + sq;
    const double a1 = 2.0 * ((a - 1.0) - (a + 1.0) * cw);
    const double a2 = (a + 1.0) - (a - 1.0) * cw - sq;
    return Bq{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

Bq k_hpf_bq(double fs) {
    const double f0 = 38.13547087602444;
    const double q = 0.5003270373238773;
    const double w0 = 2.0 * kPi * f0 / fs;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double cw = std::cos(w0);
    const double b0 = (1.0 + cw) / 2.0;
    const double b1 = -(1.0 + cw);
    const double b2 = (1.0 + cw) / 2.0;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cw;
    const double a2 = 1.0 - alpha;
    return Bq{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// Per-element mean-square K-weighted loudness (the value StreamRoom tracks in
// `last_src_lufs`, i.e. not the BS.1770 channel sum).
double k_weighted_lufs(const std::vector<float>& x, int channels, int start_frame,
                       int end_frame) {
    const int count = end_frame - start_frame;
    if (count <= 0) return -70.0;
    const Bq sos[2] = {k_shelf_bq(kFs), k_hpf_bq(kFs)};
    double total = 0.0;
    int total_samples = 0;
    std::vector<double> buf(static_cast<size_t>(count), 0.0);
    for (int c = 0; c < channels; ++c) {
        for (int i = 0; i < count; ++i) {
            buf[static_cast<size_t>(i)] =
                static_cast<double>(x[static_cast<size_t>(start_frame + i) *
                                       static_cast<size_t>(channels) +
                                   static_cast<size_t>(c)]);
        }
        for (int s = 0; s < 2; ++s) {
            const Bq& q = sos[s];
            double z1 = 0.0;
            double z2 = 0.0;
            for (int i = 0; i < count; ++i) {
                const double in = buf[static_cast<size_t>(i)];
                const double y = q.b0 * in + z1;
                z1 = q.b1 * in - q.a1 * y + z2;
                z2 = q.b2 * in - q.a2 * y;
                buf[static_cast<size_t>(i)] = y;
            }
        }
        for (int i = 0; i < count; ++i) {
            const double y = buf[static_cast<size_t>(i)];
            total += y * y;
        }
        total_samples += count;
    }
    if (total_samples == 0) return -70.0;
    const double ms = total / static_cast<double>(total_samples);
    if (ms <= 1e-30) return -70.0;
    return -0.691 + 10.0 * std::log10(ms);
}

// ---------------------------------------------------------------------------
// Signals
// ---------------------------------------------------------------------------
std::vector<float> make_test_signal() {
    std::vector<float> x(static_cast<size_t>(kFrames) * kChannels, 0.0f);
    for (int i = 0; i < kFrames; ++i) {
        const double t = static_cast<double>(i) / kFs;
        double l = 0.26 * std::sin(2.0 * kPi * 220.0 * t) +
                   0.20 * std::sin(2.0 * kPi * 6000.0 * t) +
                   0.10 * std::sin(2.0 * kPi * 880.0 * t);
        double r = 0.25 * std::sin(2.0 * kPi * 330.0 * t + 0.4) +
                   0.18 * std::sin(2.0 * kPi * 6000.0 * t + 1.1) +
                   0.09 * std::sin(2.0 * kPi * 1100.0 * t);
        if (i == kFs / 4) { l -= 0.45; r += 0.45; }  // transients
        if (i == kFs / 2) { l += 0.55; r -= 0.50; }
        x[static_cast<size_t>(i) * 2] = static_cast<float>(l);
        x[static_cast<size_t>(i) * 2 + 1] = static_cast<float>(r);
    }
    return x;
}

std::vector<float> make_low_tone_signal(int frames) {
    std::vector<float> x(static_cast<size_t>(frames) * kChannels, 0.0f);
    for (int i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / kFs;
        // Identical L/R: the wall chain's stereo narrowing is then a no-op, so
        // the independent K-weighted reference below is directly comparable.
        // 200/300 Hz complete an integer number of cycles per 480-frame block,
        // which keeps the DSP's per-block LUFS reading steady.
        const double v = 0.22 * std::sin(2.0 * kPi * 200.0 * t) +
                         0.12 * std::sin(2.0 * kPi * 300.0 * t);
        x[static_cast<size_t>(i) * 2] = static_cast<float>(v);
        x[static_cast<size_t>(i) * 2 + 1] = static_cast<float>(v);
    }
    return x;
}

std::vector<float> process_blocks(closet::StreamRoomDsp& dsp,
                                  const std::vector<float>& input, int channels,
                                  int frames) {
    std::vector<float> out = input;
    for (int pos = 0; pos < frames; pos += kBlock) {
        const int n = std::min(kBlock, frames - pos);
        dsp.process_interleaved_f32(
            out.data() + static_cast<size_t>(pos) * static_cast<size_t>(channels), n,
            channels);
    }
    return out;
}

const char* preset_name(closet::PresetId id) {
    switch (id) {
        case closet::PresetId::Bathroom: return "bathroom";
        case closet::PresetId::Kitchen: return "kitchen";
        case closet::PresetId::Hallway: return "hallway";
        case closet::PresetId::NeighborWall: return "neighbor_wall";
        case closet::PresetId::ClubToilet: return "club_toilet";
    }
    return "?";
}

closet::DspParams make_params(closet::PresetId preset, float level_db, bool match) {
    closet::DspParams p;
    p.preset = preset;
    p.level_db = level_db;
    p.enabled = true;
    p.match_lufs = match;
    return p;
}

} // namespace

int main() {
    std::printf("=== closet StreamRoomDsp test ===\n");
    std::printf("sample rate %d Hz, %d ch, %d frames (%.1f s), block %d\n", kFs,
                kChannels, kFrames, static_cast<double>(kFrames) / kFs, kBlock);

    const std::vector<float> dry_in = make_test_signal();
    const double in_rms_db = rms_dbfs(dry_in, 0, kFrames);
    const double in_6k = tone_amplitude(dry_in, kFs / 2, kFrames, 6000.0);
    std::printf("input: RMS %.2f dBFS, peak %.3f, 6 kHz amplitude %.4f\n", in_rms_db,
                static_cast<double>(peak_abs(dry_in)), in_6k);

    // ------------------------------------------------------------------
    // 1. Every preset: stability, attenuation, band noise floor.
    // ------------------------------------------------------------------
    std::printf("\n-- presets (match_lufs = false) --\n");
    for (int i = 0; i < 5; ++i) {
        const closet::PresetId preset = static_cast<closet::PresetId>(i);
        closet::StreamRoomDsp dsp(kFs, kChannels, preset);
        dsp.set_params(make_params(preset, 0.0f, false));
        const std::vector<float> out = process_blocks(dsp, dry_in, kChannels, kFrames);

        const char* name = preset_name(preset);
        const bool finite = all_finite(out);
        const float peak = peak_abs(out);
        const double out_rms_db = rms_dbfs(out, 0, kFrames);
        const double out_6k = tone_amplitude(out, kFs / 2, kFrames, 6000.0);
        const double atten_db = 20.0 * std::log10(std::max(in_6k, 1e-12) /
                                                 std::max(out_6k, 1e-12));
        const double dc = [&] {
            double s = 0.0;
            for (float v : out) s += v;
            return std::abs(s) / out.size();
        }();

        std::printf(
            "  %-13s finite=%d peak=%.3f  RMS %.2f dBFS (in %.2f)  6k %.1f dB"
            "  DC %.1e  lufs=%.1f\n",
            name, finite ? 1 : 0, static_cast<double>(peak), out_rms_db, in_rms_db,
            atten_db, dc, static_cast<double>(dsp.last_src_lufs()));

        check(finite, std::string(name) + ": output is finite");
        check(peak <= 1.0f, std::string(name) + ": output within [-1, 1]");
        check(out_rms_db < in_rms_db - 0.3,
              std::string(name) + ": broadband attenuation > 0.3 dB");
        check(atten_db > 15.0,
              std::string(name) + ": 6 kHz attenuation > 15 dB");
        check(dc < 1e-3, std::string(name) + ": negligible DC offset");
        check(std::abs(static_cast<double>(dsp.last_src_lufs()) + 70.0) < 1e-6,
              std::string(name) + ": no LUFS reading when matching is off");
    }

    // ------------------------------------------------------------------
    // 2. LUFS tracking + matching + user level.
    // ------------------------------------------------------------------
    std::printf("\n-- loudness (match_lufs = true) --\n");
    // Give the loudness AGC (and the synthetic room tail) time to settle, then
    // measure the last second.
    const int lufs_frames = 5 * kFs;
    const std::vector<float> low_in = make_low_tone_signal(lufs_frames);
    const double src_ref_lufs = k_weighted_lufs(low_in, kChannels, 0, lufs_frames);
    const double in_low_rms = rms_dbfs(low_in, 0, lufs_frames);

    {
        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::NeighborWall);
        dsp.set_params(make_params(closet::PresetId::NeighborWall, 0.0f, true));
        const std::vector<float> out =
            process_blocks(dsp, low_in, kChannels, lufs_frames);

        const double reported = static_cast<double>(dsp.last_src_lufs());
        const double out_lufs =
            k_weighted_lufs(out, kChannels, lufs_frames - kFs, lufs_frames);
        std::printf(
            "  source LUFS %.2f (ref %.2f)  matched output %.2f LUFS (last second)  "
            "RMS %.2f dBFS\n",
            reported, src_ref_lufs, out_lufs,
            rms_dbfs(out, lufs_frames - kFs, lufs_frames));

        check(all_finite(out), "lufs: output is finite");
        check(std::abs(reported - src_ref_lufs) < 0.15,
              "lufs: last_src_lufs matches independent K-weighting");
        check(std::abs(out_lufs - src_ref_lufs) < 2.0,
              "lufs: matched output loudness within 2 LU");
        check(peak_abs(out) <= 1.0f, "lufs: output within [-1, 1]");
        check(in_low_rms > -30.0, "lufs: test signal is not tiny");
    }

    {
        // -9 dB user level: output should sit ~9 dB below the matched level.
        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::NeighborWall);
        dsp.set_params(make_params(closet::PresetId::NeighborWall, -9.0f, true));
        const std::vector<float> out =
            process_blocks(dsp, low_in, kChannels, lufs_frames);
        const double out_lufs =
            k_weighted_lufs(out, kChannels, lufs_frames - kFs, lufs_frames);
        const double delta = out_lufs - src_ref_lufs;
        std::printf("  level -9 dB: output LUFS %.2f (delta %+.2f LU)\n", out_lufs,
                    delta);
        check(std::abs(delta + 9.0) < 2.0, "level_db shifts matched loudness by -9 dB");
    }

    // ------------------------------------------------------------------
    // 3. Hot signal: limiter + soft clip must keep the output bounded.
    // ------------------------------------------------------------------
    std::printf("\n-- limiter / soft clip --\n");
    {
        std::vector<float> hot(static_cast<size_t>(kFs) * kChannels, 0.0f);
        for (int i = 0; i < kFs; ++i) {
            const double t = static_cast<double>(i) / kFs;
            const float v = static_cast<float>(0.99 * std::sin(2.0 * kPi * 200.0 * t));
            hot[static_cast<size_t>(i) * 2] = v;
            hot[static_cast<size_t>(i) * 2 + 1] = v;
        }
        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::NeighborWall);
        dsp.set_params(make_params(closet::PresetId::NeighborWall, 12.0f, false));
        const std::vector<float> out = process_blocks(dsp, hot, kChannels, kFs);
        const float peak = peak_abs(out);
        std::printf("  +12 dB hot input: peak %.3f, RMS %.2f dBFS\n",
                    static_cast<double>(peak), rms_dbfs(out, 0, kFs));
        check(all_finite(out), "limiter: hot output is finite");
        check(peak <= 1.0f, "limiter: hot output does not clip");
        check(peak > 0.5f, "limiter: hot output is not silent");
    }

    // ------------------------------------------------------------------
    // 4. Bypass, mono and silence.
    // ------------------------------------------------------------------
    std::printf("\n-- bypass / mono / silence --\n");
    {
        closet::DspParams p = make_params(closet::PresetId::Hallway, 0.0f, true);
        p.enabled = false;
        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::Hallway);
        dsp.set_params(p);
        const std::vector<float> out = process_blocks(dsp, dry_in, kChannels, kFrames);
        bool identical = (out.size() == dry_in.size());
        for (size_t i = 0; identical && i < out.size(); ++i) {
            identical = (out[i] == dry_in[i]);
        }
        std::printf("  bypass bit-identical: %d\n", identical ? 1 : 0);
        check(identical, "bypass leaves samples untouched");
    }
    {
        // Mono: duplicate to stereo, then fold back.
        std::vector<float> mono(static_cast<size_t>(kFs));
        for (int i = 0; i < kFs; ++i) {
            mono[static_cast<size_t>(i)] = static_cast<float>(
                0.3 * std::sin(2.0 * kPi * 250.0 * static_cast<double>(i) / kFs));
        }
        closet::StreamRoomDsp dsp(kFs, 1, closet::PresetId::Bathroom);
        dsp.set_params(make_params(closet::PresetId::Bathroom, 0.0f, true));
        for (int pos = 0; pos < kFs; pos += kBlock) {
            const int n = std::min(kBlock, kFs - pos);
            dsp.process_interleaved_f32(mono.data() + pos, n, 1);
        }
        std::printf("  mono peak %.3f\n", static_cast<double>(peak_abs(mono)));
        check(all_finite(mono), "mono: output is finite");
        check(peak_abs(mono) <= 1.0f, "mono: output within [-1, 1]");
        check(peak_abs(mono) > 1e-4f, "mono: output is not silent");
    }
    {
        std::vector<float> silence(static_cast<size_t>(kFs) * kChannels, 0.0f);
        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::NeighborWall);
        dsp.set_params(make_params(closet::PresetId::NeighborWall, 0.0f, true));
        const std::vector<float> out = process_blocks(dsp, silence, kChannels, kFs);
        std::printf("  silence peak %.1e, lufs %.1f\n",
                    static_cast<double>(peak_abs(out)),
                    static_cast<double>(dsp.last_src_lufs()));
        check(all_finite(out), "silence: output is finite");
        check(peak_abs(out) == 0.0f, "silence: output stays silent");
        check(std::abs(static_cast<double>(dsp.last_src_lufs()) + 70.0) < 1e-6,
              "silence: LUFS stays at the initial value");
    }

    // ------------------------------------------------------------------
    // 5. Impulse response: tail exists and decays; preset switches are safe.
    // ------------------------------------------------------------------
    std::printf("\n-- impulse / preset switching --\n");
    {
        const int frames = kFs;
        std::vector<float> imp(static_cast<size_t>(frames) * kChannels, 0.0f);
        imp[static_cast<size_t>(kFs / 4) * 2] = 0.9f;
        imp[static_cast<size_t>(kFs / 4) * 2 + 1] = 0.9f;

        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::Hallway);
        dsp.set_params(make_params(closet::PresetId::Hallway, 0.0f, false));
        const std::vector<float> out = process_blocks(dsp, imp, kChannels, frames);

        auto energy = [&](int a, int b) {
            double e = 0.0;
            for (int i = a; i < b; ++i) {
                for (int c = 0; c < kChannels; ++c) {
                    const double v = out[static_cast<size_t>(i) * kChannels + c];
                    e += v * v;
                }
            }
            return e;
        };
        const double early = energy(kFs / 4, kFs / 4 + kFs / 10);
        const double late = energy(3 * kFs / 4, kFs - 1);
        std::printf("  hallway tail energy early %.3e late %.3e (ratio %.3f)\n",
                    early, late, late / std::max(early, 1e-30));
        check(all_finite(out), "impulse: output is finite");
        check(early > 1e-10, "impulse: room response has energy");
        check(late > 1e-14, "impulse: tail extends in time");
        check(late < early, "impulse: tail decays");

        // Switch presets on a live instance; must stay stable and reset cleanly.
        bool ok = true;
        for (int i = 0; i < 5; ++i) {
            const closet::PresetId preset = static_cast<closet::PresetId>((i + 2) % 5);
            dsp.set_params(make_params(preset, 0.0f, (i % 2) == 0));
            const std::vector<float> o = process_blocks(dsp, dry_in, kChannels, kFrames);
            ok = ok && all_finite(o) && peak_abs(o) <= 1.0f;
        }
        std::printf("  preset switching stable: %d\n", ok ? 1 : 0);
        check(ok, "preset switching stays finite and bounded");
    }

    // ------------------------------------------------------------------
    // 6. Timing (informational).
    // ------------------------------------------------------------------
    std::printf("\n-- timing --\n");
    {
        closet::StreamRoomDsp dsp(kFs, kChannels, closet::PresetId::NeighborWall);
        dsp.set_params(make_params(closet::PresetId::NeighborWall, 0.0f, true));
        std::vector<float> out = dry_in;
        const clock_t t0 = std::clock();
        for (int rep = 0; rep < 3; ++rep) {
            out = dry_in;
            for (int pos = 0; pos < kFrames; pos += kBlock) {
                const int n = std::min(kBlock, kFrames - pos);
                dsp.process_interleaved_f32(
                    out.data() + static_cast<size_t>(pos) * kChannels, n, kChannels);
            }
        }
        const double sec = static_cast<double>(std::clock() - t0) / CLOCKS_PER_SEC;
        const double audio = 3.0 * static_cast<double>(kFrames) / kFs;
        std::printf("  %.3f s CPU for %.1f s audio (%.2fx realtime), finite=%d\n", sec,
                    audio, audio / std::max(sec, 1e-9), all_finite(out) ? 1 : 0);
    }

    std::printf("\n=== %s: %d checks, %d failure(s) ===\n",
                g_failures == 0 ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
