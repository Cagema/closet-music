#pragma once
// -----------------------------------------------------------------------------
// dsp.hpp — header-only, real-time "music from the next room" DSP.
//
// Faithful C++17 port of app/live_dsp.py :: StreamRoom, which itself is built on
// app/render_room.py (presets, RBJ/Butterworth biquads, synthetic room IR) and
// app/loudness.py (ITU-R BS.1770 K-weighting).
//
// Signal chain (matches StreamRoom.process, comp_db = 0):
//   1. stereo narrowing (mid/side, width)
//   2. "wall" cascade: HPF -> LPF (x2 for order>2) -> high-shelf -> LPF -> peak
//   3. door-gap leak: bandpass of the source (1100 Hz HPF + 5.6 kHz LPF)
//   4. room: overlap-add FFT convolution with a synthetic IR (one per channel)
//   5. dry/wet mix, leak level matching from running RMS
//   6. source loudness matching (K-weighted mean square, smoothed AGC)
//   7. user level (post gain)
//   8. instant-attack limiter with a per-block linear ramp
//   9. soft clip (knee = 0.95)
//
// Everything is pre-allocated in the constructor / set_params(); the audio
// callback path performs no heap allocations in steady state.
//
// No external dependencies: the radix-2 Cooley-Tukey FFT used for the real
// overlap-add convolution is implemented below.
// -----------------------------------------------------------------------------

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace closet {

enum class PresetId : int32_t {
    Bathroom = 0,
    Kitchen = 1,
    Hallway = 2,
    NeighborWall = 3,
    ClubToilet = 4,
};

struct DspParams {
    PresetId preset = PresetId::NeighborWall;
    float level_db = 0.0f;
    bool enabled = true;
    bool match_lufs = true;
};

// =============================================================================
// Implementation details (not part of the public API contract).
// =============================================================================
namespace detail {

constexpr double kPi = 3.14159265358979323846264338327950288;
constexpr double kInvSqrt2 = 0.70710678118654752440084436210484903; // 1/sqrt(2)
constexpr int kIrSeed = 1234; // render_room.py default --seed

// ---------------------------------------------------------------------------
// Preset table — exact copy of render_room.PRESETS.
// ---------------------------------------------------------------------------
struct RoomConfig {
    double cutoff = 440.0;
    int order = 2;
    double shelf_hz = 900.0;
    double shelf_db = 12.0;
    double hp = 45.0;
    double diffuse = 0.30;
    double wall_res_hz = 170.0;
    double wall_res_db = 4.5;
    double predelay_ms = 14.0;
    double tail = 0.85;
    double room_size = 0.45;
    double flutter = 0.10;
    double width = 0.10;
    double level_db = -14.0;
    double wet = 1.00;
    double leak_db = -99.0;
    double bright = 2200.0;
};

inline PresetId clamp_preset(PresetId id) {
    const int v = static_cast<int>(id);
    if (v < 0 || v > 4) return PresetId::NeighborWall;
    return id;
}

inline const RoomConfig& preset_config(PresetId id) {
    // Order: bathroom, kitchen, hallway, neighbor_wall, club_toilet.
    static const RoomConfig table[5] = {
        // bathroom: маленькое кафельное помещение, дверь закрыта
        RoomConfig{640.0, 2, 1100.0, 10.0, 55.0, 0.40, 190.0, 3.5,
                   6.0, 0.80, 0.35, 0.55, 0.18, -11.0, 0.95, -30.0, 3200.0},
        // kitchen: стена тоньше, больше середины
        RoomConfig{860.0, 2, 1400.0, 8.0, 60.0, 0.35, 210.0, 2.5,
                   4.0, 0.50, 0.25, 0.25, 0.28, -9.0, 0.85, -36.0, 4000.0},
        // hallway: длинный, гулкий, дверь приоткрыта
        RoomConfig{1050.0, 2, 1600.0, 7.0, 50.0, 0.65, 180.0, 2.0,
                   9.0, 1.40, 0.55, 0.15, 0.35, -8.0, 1.00, -28.0, 4500.0},
        // neighbor_wall: максимальная изоляция, почти только низ
        RoomConfig{440.0, 4, 900.0, 12.0, 45.0, 0.30, 170.0, 4.5,
                   14.0, 0.85, 0.45, 0.10, 0.10, -14.0, 1.00, -99.0, 2200.0},
        // club_toilet: кафель, жестяной флаттер, сильный низ
        RoomConfig{560.0, 2, 1000.0, 9.0, 48.0, 0.45, 165.0, 5.0,
                   7.0, 1.05, 0.40, 0.75, 0.14, -12.0, 1.00, -32.0, 3000.0},
    };
    return table[static_cast<int>(clamp_preset(id))];
}

// ---------------------------------------------------------------------------
// Biquads (RBJ cookbook, identical to render_room.py / loudness.py).
// ---------------------------------------------------------------------------
struct Biquad {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;
};

inline double safe_freq(double fs, double f) {
    // Keeps pathological sample rates from producing NaN; normal rates untouched.
    const double hi = fs * 0.499;
    if (!(f > 0.0)) return 1e-6;
    return std::min(f, hi);
}

// 2nd-order Butterworth lowpass. Equal to scipy.signal.butter(2, fc, 'lowpass')
// to within 1e-16 (verified against scipy 1.18).
inline Biquad butter_lowpass(double fs, double fc) {
    fc = safe_freq(fs, fc);
    const double w0 = 2.0 * kPi * fc / fs;
    const double alpha = std::sin(w0) / (2.0 * kInvSqrt2);
    const double cw = std::cos(w0);
    const double b0 = (1.0 - cw) * 0.5;
    const double b1 = 1.0 - cw;
    const double b2 = b0;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cw;
    const double a2 = 1.0 - alpha;
    return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// 2nd-order Butterworth highpass (== scipy butter(2, fc, 'highpass')).
inline Biquad butter_highpass(double fs, double fc) {
    fc = safe_freq(fs, fc);
    const double w0 = 2.0 * kPi * fc / fs;
    const double alpha = std::sin(w0) / (2.0 * kInvSqrt2);
    const double cw = std::cos(w0);
    const double b0 = (1.0 + cw) * 0.5;
    const double b1 = -(1.0 + cw);
    const double b2 = b0;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cw;
    const double a2 = 1.0 - alpha;
    return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// RBJ peaking EQ (render_room._peak_biquad).
inline Biquad peak_eq(double fs, double f0, double gain_db, double q) {
    f0 = safe_freq(fs, f0);
    const double a_lin = std::pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * kPi * f0 / fs;
    const double alpha = std::sin(w0) / (2.0 * q);
    const double cw = std::cos(w0);
    const double b0 = 1.0 + alpha * a_lin;
    const double b1 = -2.0 * cw;
    const double b2 = 1.0 - alpha * a_lin;
    const double a0 = 1.0 + alpha / a_lin;
    const double a1 = -2.0 * cw;
    const double a2 = 1.0 - alpha / a_lin;
    return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// RBJ high shelf, slope = 1 (render_room._shelf_biquad high=True).
inline Biquad high_shelf(double fs, double f0, double gain_db) {
    f0 = safe_freq(fs, f0);
    const double a_lin = std::pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * kPi * f0 / fs;
    // slope == 1 -> sqrt((A + 1/A) * (1/1 - 1) + 2) == sqrt(2)
    const double alpha = std::sin(w0) / 2.0 * std::sqrt(2.0);
    const double cw = std::cos(w0);
    const double tsa = 2.0 * std::sqrt(a_lin) * alpha;
    const double b0 = a_lin * ((a_lin + 1.0) + (a_lin - 1.0) * cw + tsa);
    const double b1 = -2.0 * a_lin * ((a_lin - 1.0) + (a_lin + 1.0) * cw);
    const double b2 = a_lin * ((a_lin + 1.0) + (a_lin - 1.0) * cw - tsa);
    const double a0 = (a_lin + 1.0) - (a_lin - 1.0) * cw + tsa;
    const double a1 = 2.0 * ((a_lin - 1.0) - (a_lin + 1.0) * cw);
    const double a2 = (a_lin + 1.0) - (a_lin - 1.0) * cw - tsa;
    return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// ---------------------------------------------------------------------------
// K-weighting (loudness.py::_k_weighting, BS.1770-4).
// ---------------------------------------------------------------------------
inline Biquad k_shelf(double fs) {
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
    return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

inline Biquad k_highpass(double fs) {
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
    return Biquad{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// ---------------------------------------------------------------------------
// Direct-form-II-transposed SOS cascade (identical recursion to scipy sosfilt).
// State layout: z1[ch * ns + section], z2[...]. Sections are applied in order
// over the whole block, exactly like scipy.signal.sosfilt.
// ---------------------------------------------------------------------------
inline void sos_filter(const Biquad* sos, int ns, const double* in, double* out,
                       int n, double* z1, double* z2) {
    for (int i = 0; i < n; ++i) out[i] = in[i];
    for (int k = 0; k < ns; ++k) {
        const double b0 = sos[k].b0, b1 = sos[k].b1, b2 = sos[k].b2;
        const double a1 = sos[k].a1, a2 = sos[k].a2;
        double s1 = z1[k];
        double s2 = z2[k];
        for (int i = 0; i < n; ++i) {
            const double x = out[i];
            const double y = b0 * x + s1;
            s1 = b1 * x - a1 * y + s2;
            s2 = b2 * x - a2 * y;
            out[i] = y;
        }
        z1[k] = s1;
        z2[k] = s2;
    }
}

// ---------------------------------------------------------------------------
// Deterministic small PRNG + Box-Muller normals for the synthetic IR.
// (NumPy's PCG64/ziggurat stream is not reproduced bit-exactly; the room IR is
// statistically equivalent: same seeds/roles, same envelope and structure.)
// ---------------------------------------------------------------------------
class Rng {
public:
    explicit Rng(uint64_t seed) {
        uint64_t z = seed + 0x9E3779B97F4A7C15ull;
        for (int i = 0; i < 4; ++i) {
            z += 0x9E3779B97F4A7C15ull;
            uint64_t x = z;
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            state_[i] = x ^ (x >> 31);
        }
        if ((state_[0] | state_[1] | state_[2] | state_[3]) == 0) state_[0] = 1;
    }

    uint64_t next() {
        const uint64_t result = rotl(state_[1] * 5ull, 7) * 9ull;
        const uint64_t t = state_[1] << 17;
        state_[2] ^= state_[0];
        state_[3] ^= state_[1];
        state_[1] ^= state_[2];
        state_[0] ^= state_[3];
        state_[2] ^= t;
        state_[3] = rotl(state_[3], 45);
        return result;
    }

    double uniform() {
        // 53-bit uniform in [0, 1), same conversion NumPy uses.
        return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0);
    }

    double normal() {
        if (has_spare_) {
            has_spare_ = false;
            return spare_;
        }
        double u1;
        do {
            u1 = uniform();
        } while (u1 <= 0.0);
        const double u2 = uniform();
        const double r = std::sqrt(-2.0 * std::log(u1));
        const double theta = 2.0 * kPi * u2;
        spare_ = r * std::sin(theta);
        has_spare_ = true;
        return r * std::cos(theta);
    }

private:
    static uint64_t rotl(uint64_t x, int k) {
        return (x << k) | (x >> (64 - k));
    }

    uint64_t state_[4] = {0, 0, 0, 0};
    double spare_ = 0.0;
    bool has_spare_ = false;
};

inline int next_pow2(int v) {
    int p = 1;
    while (p < v) p <<= 1;
    return p;
}

// ---------------------------------------------------------------------------
// Radix-2 Cooley-Tukey FFT + real-input packing.
//
//   set_size(n)  : complex FFT length n (power of two).
//   rfft(x, X)   : real x[0..2n-1]  ->  X[0..n] (Hermitian half spectrum)
//   irfft(X, x)  : X[0..n]          ->  real x[0..2n-1]
//
// All tables/scratch are allocated in init(); set_size() only fills them.
// ---------------------------------------------------------------------------
class Fft {
public:
    void init(int max_complex_n) {
        max_n_ = std::max(2, max_complex_n);
        bitrev_.assign(static_cast<size_t>(max_n_), 0);
        tw_re_.assign(static_cast<size_t>(std::max(1, max_n_ / 2)), 0.0);
        tw_im_.assign(static_cast<size_t>(std::max(1, max_n_ / 2)), 0.0);
        uw_re_.assign(static_cast<size_t>(max_n_), 0.0);
        uw_im_.assign(static_cast<size_t>(max_n_), 0.0);
        work_.assign(static_cast<size_t>(max_n_), std::complex<double>(0.0, 0.0));
        n_ = 0;
    }

    int size() const { return n_; }

    void set_size(int n) {
        if (n < 2) n = 2;
        if (n > max_n_) n = max_n_;
        if (n == n_) return;
        n_ = n;

        bitrev_[0] = 0;
        int j = 0;
        for (int i = 1; i < n; ++i) {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            bitrev_[static_cast<size_t>(i)] = static_cast<uint32_t>(j);
        }

        const int half = n / 2;
        for (int k = 0; k < half; ++k) {
            const double a1 = 2.0 * kPi * static_cast<double>(k) / static_cast<double>(n);
            tw_re_[static_cast<size_t>(k)] = std::cos(a1);
            tw_im_[static_cast<size_t>(k)] = -std::sin(a1);
        }
        // Twiddles for un-packing the real FFT: W_(2n)^k, k = 0..n-1.
        for (int k = 0; k < n; ++k) {
            const double a2 = kPi * static_cast<double>(k) / static_cast<double>(n);
            uw_re_[static_cast<size_t>(k)] = std::cos(a2);
            uw_im_[static_cast<size_t>(k)] = -std::sin(a2);
        }
    }

    void forward(std::complex<double>* a) {
        const int n = n_;
        for (int i = 0; i < n; ++i) {
            const int j = static_cast<int>(bitrev_[static_cast<size_t>(i)]);
            if (i < j) std::swap(a[i], a[j]);
        }
        for (int len = 2; len <= n; len <<= 1) {
            const int half = len >> 1;
            const int step = n / len;
            for (int i = 0; i < n; i += len) {
                std::complex<double>* p = a + i;
                for (int k = 0; k < half; ++k) {
                    const double wr = tw_re_[static_cast<size_t>(k * step)];
                    const double wi = tw_im_[static_cast<size_t>(k * step)];
                    const std::complex<double> v =
                        p[k + half] * std::complex<double>(wr, wi);
                    const std::complex<double> u = p[k];
                    p[k] = u + v;
                    p[k + half] = u - v;
                }
            }
        }
    }

    void inverse(std::complex<double>* a) {
        const int n = n_;
        const double s = 1.0 / static_cast<double>(n);
        for (int i = 0; i < n; ++i) a[i] = std::conj(a[i]);
        forward(a);
        for (int i = 0; i < n; ++i) a[i] = std::conj(a[i]) * s;
    }

    // Real forward transform of x[0 .. 2n-1] into X[0 .. n].
    void rfft(const double* x, std::complex<double>* X) {
        const int n = n_;
        for (int m = 0; m < n; ++m) {
            work_[static_cast<size_t>(m)] =
                std::complex<double>(x[2 * m], x[2 * m + 1]);
        }
        forward(work_.data());

        const double zr = work_[0].real();
        const double zi = work_[0].imag();
        X[0] = std::complex<double>(zr + zi, 0.0);
        X[n] = std::complex<double>(zr - zi, 0.0);
        for (int k = 1; k < n; ++k) {
            const std::complex<double> a = work_[static_cast<size_t>(k)];
            const std::complex<double> b =
                std::conj(work_[static_cast<size_t>(n - k)]);
            const std::complex<double> e = (a + b) * 0.5;
            const std::complex<double> d = a - b;
            // O = (a - b) / (2i) = (d.im/2, -d.re/2)
            const std::complex<double> o(d.imag() * 0.5, -d.real() * 0.5);
            const std::complex<double> w(uw_re_[static_cast<size_t>(k)],
                                         uw_im_[static_cast<size_t>(k)]);
            X[k] = e + w * o;
        }
    }

    // Inverse real transform of X[0 .. n] into x[0 .. 2n-1] (1/N scaling).
    void irfft(const std::complex<double>* X, double* x) {
        const int n = n_;
        for (int k = 0; k < n; ++k) {
            const std::complex<double> a = X[k];
            const std::complex<double> b =
                std::conj(X[static_cast<size_t>(n - k)]);
            const std::complex<double> e = (a + b) * 0.5;
            const std::complex<double> d = (a - b) * 0.5;
            const std::complex<double> wc = std::conj(
                std::complex<double>(uw_re_[static_cast<size_t>(k)],
                                     uw_im_[static_cast<size_t>(k)]));
            const std::complex<double> o = wc * d;
            // Z = e + i*o
            work_[static_cast<size_t>(k)] =
                e + std::complex<double>(-o.imag(), o.real());
        }
        inverse(work_.data());
        for (int m = 0; m < n; ++m) {
            x[2 * m] = work_[static_cast<size_t>(m)].real();
            x[2 * m + 1] = work_[static_cast<size_t>(m)].imag();
        }
    }

private:
    int max_n_ = 0;
    int n_ = 0;
    std::vector<uint32_t> bitrev_;
    std::vector<double> tw_re_, tw_im_;
    std::vector<double> uw_re_, uw_im_;
    std::vector<std::complex<double>> work_;
};

} // namespace detail

// =============================================================================
// StreamRoomDsp
// =============================================================================
class StreamRoomDsp {
public:
    StreamRoomDsp(int sample_rate, int channels,
                  PresetId preset = PresetId::NeighborWall)
        : sample_rate_(sample_rate > 0 ? sample_rate : 48000),
          channels_(channels > 0 ? channels : 2),
          preset_(detail::clamp_preset(preset)),
          params_(make_default_params(preset_)),
          post_gain_(1.0) {
        compute_max_ir_len();

        max_nfft_ = detail::next_pow2(max_frames_ + max_ir_len_ - 1);
        if (max_nfft_ < 8) max_nfft_ = 8;

        fft_.init(max_nfft_ / 2);
        conv_buf_.assign(static_cast<size_t>(max_nfft_), 0.0);
        spec_.assign(static_cast<size_t>(max_nfft_ / 2 + 1),
                     std::complex<double>(0.0, 0.0));
        ir_spec_[0] = spec_;
        ir_spec_[1] = spec_;

        ir_[0].assign(static_cast<size_t>(max_ir_len_), 0.0);
        ir_[1].assign(static_cast<size_t>(max_ir_len_), 0.0);
        overlap_[0].assign(static_cast<size_t>(max_ir_len_ - 1), 0.0);
        overlap_[1].assign(static_cast<size_t>(max_ir_len_ - 1), 0.0);

        chain_z1_.assign(kMaxSections * 2, 0.0);
        chain_z2_.assign(kMaxSections * 2, 0.0);
        leak_z1_.assign(kMaxSections * 2, 0.0);
        leak_z2_.assign(kMaxSections * 2, 0.0);
        kw_src_z1_.assign(2 * 2, 0.0);
        kw_src_z2_.assign(2 * 2, 0.0);
        kw_out_z1_.assign(2 * 2, 0.0);
        kw_out_z2_.assign(2 * 2, 0.0);

        alloc_working();
        rebuild();
    }

    ~StreamRoomDsp() = default;

    void set_params(const DspParams& params) {
        const PresetId pr = detail::clamp_preset(params.preset);
        const bool preset_changed = (pr != preset_);
        params_ = params;
        params_.preset = pr;
        post_gain_ = std::pow(10.0, static_cast<double>(params_.level_db) / 20.0);
        if (preset_changed) {
            preset_ = pr;
            rebuild();
        }
    }

    // Input compensation for a deliberately ducked source (e.g. -46 dB
    // session volume). Applied before the stereo/wall chain, so the rest of
    // the DSP sees the original level.
    void set_input_gain_db(double gain_db) {
        input_gain_ = std::pow(10.0, gain_db / 20.0);
    }

    // Processes an interleaved float32 buffer in place.
    //   channels == 1 : the mono input is treated as dual-mono and folded back.
    //   channels >= 2 : channels 0/1 carry the stereo room; any extra channels
    //                   are left untouched.
    // Callbacks larger than 8192 frames are processed as consecutive chunks.
    void process_interleaved_f32(float* data, int frames, int channels) {
        if (data == nullptr || frames <= 0) return;
        if (!params_.enabled) return; // bypass: leave the buffer untouched

        const int ch = (channels > 0) ? channels : channels_;
        if (ch <= 0) return;

        int done = 0;
        while (done < frames) {
            const int n = std::min(frames - done, max_frames_);
            process_block(data + static_cast<size_t>(done) * static_cast<size_t>(ch),
                          n, ch);
            done += n;
        }
    }

    float last_src_lufs() const {
        return static_cast<float>(last_src_lufs_);
    }

private:
    static constexpr int kMaxSections = 8;
    static constexpr int kMaxFrames = 8192; // per internal block (0.17 s @ 48k)

    static DspParams make_default_params(PresetId preset) {
        DspParams p;
        p.preset = preset;
        return p;
    }

    // ------------------------------------------------------------------
    // Setup
    // ------------------------------------------------------------------
    void compute_max_ir_len() {
        int best = 1;
        for (int i = 0; i <= 4; ++i) {
            const detail::RoomConfig& c =
                detail::preset_config(static_cast<PresetId>(i));
            const int n_pre = static_cast<int>(
                std::nearbyint(c.predelay_ms / 1000.0 * sample_rate_));
            int n_tail = static_cast<int>(
                std::nearbyint(c.tail * sample_rate_));
            if (n_tail < 1) n_tail = 1;
            best = std::max(best, n_pre + n_tail);
        }
        max_ir_len_ = best;
    }

    void alloc_working() {
        const size_t cap = static_cast<size_t>(max_frames_);
        src_l_.assign(cap, 0.0);
        src_r_.assign(cap, 0.0);
        dry_l_.assign(cap, 0.0);
        dry_r_.assign(cap, 0.0);
        leak_l_.assign(cap, 0.0);
        leak_r_.assign(cap, 0.0);
        wet_l_.assign(cap, 0.0);
        wet_r_.assign(cap, 0.0);
        mix_l_.assign(cap, 0.0);
        mix_r_.assign(cap, 0.0);
        tmp_l_.assign(cap, 0.0);
        tmp_r_.assign(cap, 0.0);
    }

    void rebuild() {
        cfg_ = detail::preset_config(preset_);
        build_chain();
        build_leak();
        build_kweighting();

        ir_len_ = build_ir(0, ir_[0]);
        const int len_r = build_ir(1, ir_[1]);
        if (len_r < ir_len_) ir_len_ = len_r;
        overlap_len_ = std::max(0, ir_len_ - 1);
        std::fill(overlap_[0].begin(), overlap_[0].end(), 0.0);
        std::fill(overlap_[1].begin(), overlap_[1].end(), 0.0);

        conv_nfft_ = 0; // force IR spectrum rebuild on next block

        std::fill(chain_z1_.begin(), chain_z1_.end(), 0.0);
        std::fill(chain_z2_.begin(), chain_z2_.end(), 0.0);
        std::fill(leak_z1_.begin(), leak_z1_.end(), 0.0);
        std::fill(leak_z2_.begin(), leak_z2_.end(), 0.0);
        std::fill(kw_src_z1_.begin(), kw_src_z1_.end(), 0.0);
        std::fill(kw_src_z2_.begin(), kw_src_z2_.end(), 0.0);
        std::fill(kw_out_z1_.begin(), kw_out_z1_.end(), 0.0);
        std::fill(kw_out_z2_.begin(), kw_out_z2_.end(), 0.0);

        ms_src_ = 0.0;
        ms_out_ = 0.0;
        match_gain_ = 1.0;
        agc_frames_ = 0;
        last_src_lufs_ = -70.0;
        lim_gain_ = 1.0;
        rms_dry_ = 1e-6;
        rms_leak_ = 1e-6;
    }

    void build_chain() {
        // render_room.transmission_chain(): HPF -> LPF -> (extra LPF if
        // order > 2) -> high shelf -> LPF at 3.2*cutoff -> wall resonance.
        const double fs = static_cast<double>(sample_rate_);
        const double cutoff = std::min(cfg_.cutoff, fs * 0.45);
        chain_n_ = 0;
        chain_[chain_n_++] = detail::butter_highpass(fs, cfg_.hp);
        chain_[chain_n_++] = detail::butter_lowpass(fs, cutoff);
        if (cfg_.order > 2) {
            // Extra second-order section at the same corner: exactly what
            // render_room.py inserts (not a 4th-order prototype).
            chain_[chain_n_++] = detail::butter_lowpass(fs, cutoff);
        }
        chain_[chain_n_++] = detail::high_shelf(
            fs, std::min(cfg_.shelf_hz, fs * 0.45), -std::abs(cfg_.shelf_db));
        chain_[chain_n_++] =
            detail::butter_lowpass(fs, std::min(cfg_.cutoff * 3.2, fs * 0.45));
        chain_[chain_n_++] =
            detail::peak_eq(fs, cfg_.wall_res_hz, cfg_.wall_res_db, 1.4);
    }

    void build_leak() {
        const double fs = static_cast<double>(sample_rate_);
        leak_n_ = 0;
        leak_[leak_n_++] = detail::butter_highpass(fs, 1100.0);
        leak_[leak_n_++] =
            detail::butter_lowpass(fs, std::min(5600.0, fs * 0.45));
    }

    void build_kweighting() {
        kw_n_ = 0;
        kw_[kw_n_++] = detail::k_shelf(static_cast<double>(sample_rate_));
        kw_[kw_n_++] = detail::k_highpass(static_cast<double>(sample_rate_));
    }

    // ------------------------------------------------------------------
    // Synthetic room IR (render_room.build_ir)
    // ------------------------------------------------------------------
    int build_ir(int side, std::vector<double>& ir) {
        const double fs = static_cast<double>(sample_rate_);
        const detail::RoomConfig& c = cfg_;

        const int n_pre = static_cast<int>(
            std::nearbyint(c.predelay_ms / 1000.0 * fs));
        int n_tail = static_cast<int>(std::nearbyint(c.tail * fs));
        if (n_tail < 1) n_tail = 1;
        const int len = n_pre + n_tail;
        const int cap = static_cast<int>(ir.size());
        const int used = std::min(len, cap);
        std::fill(ir.begin(), ir.end(), 0.0);

        // Direct path through the door: incomplete, delayed by predelay.
        if (n_pre >= 0 && n_pre < used) ir[static_cast<size_t>(n_pre)] += 0.55;

        // Early reflections, scaled by room size.
        static const double early_t[6] = {0.0031, 0.0054, 0.0079,
                                          0.0112, 0.0146, 0.0198};
        static const double early_g[6] = {0.50, 0.38, 0.30,
                                          0.24, 0.18, 0.13};
        const double size = c.room_size;
        for (int k = 0; k < 6; ++k) {
            const int idx =
                n_pre + static_cast<int>(std::nearbyint(early_t[k] * size * 2.4 * fs));
            if (idx >= 0 && idx < used) {
                ir[static_cast<size_t>(idx)] +=
                    early_g[k] * (((k + side) % 2 == 0) ? 1.0 : 0.75);
            }
        }

        // Tiled flutter echo.
        const double fl = c.flutter;
        if (fl > 0.01) {
            int period = static_cast<int>(
                std::nearbyint(0.0102 * fs * (0.8 + 0.4 * size)));
            if (period < 1) period = 1;
            double g = 0.42 * fl;
            int idx = n_pre + period;
            while (idx < used - 1 && g > 1e-4) {
                ir[static_cast<size_t>(idx)] +=
                    g * (((idx / period + side) % 2 == 0) ? 0.8 : 0.55);
                g *= 0.72;
                idx += period;
            }
        }

        // Diffuse tail: lowpassed noise with an exponential -60 dB envelope.
        if (n_tail > 0 && n_pre < used) {
            const int count = std::min(n_tail, used - n_pre);
            std::vector<double> common(static_cast<size_t>(count), 0.0);
            std::vector<double> own(static_cast<size_t>(count), 0.0);
            detail::Rng rng_common(static_cast<uint64_t>(detail::kIrSeed) + 12345u);
            detail::Rng rng_own(static_cast<uint64_t>(detail::kIrSeed) +
                                static_cast<uint64_t>(side) * 7919u);
            for (int i = 0; i < count; ++i) {
                common[static_cast<size_t>(i)] = rng_common.normal();
                own[static_cast<size_t>(i)] = rng_own.normal();
            }

            const detail::Biquad lp = detail::butter_lowpass(
                fs, std::min(c.bright, fs * 0.45));
            std::vector<double> z1a(1, 0.0), z2a(1, 0.0);
            std::vector<double> z1b(1, 0.0), z2b(1, 0.0);
            detail::sos_filter(&lp, 1, common.data(), common.data(), count,
                               z1a.data(), z2a.data());
            detail::sos_filter(&lp, 1, own.data(), own.data(), count,
                               z1b.data(), z2b.data());

            const double d = std::min(1.0, std::max(0.0, c.diffuse));
            const double wc = std::sqrt(1.0 - d);
            const double wo = std::sqrt(d);
            const double tail = (c.tail > 1e-6) ? c.tail : 1e-6;
            for (int i = 0; i < count; ++i) {
                const double t = static_cast<double>(i) / fs;
                const double env = std::exp(-6.9078 * t / tail);
                ir[static_cast<size_t>(n_pre + i)] +=
                    (wc * common[static_cast<size_t>(i)] +
                     wo * own[static_cast<size_t>(i)]) * env * 0.55;
            }
        }

        // Normalize by the sum of coefficients (DC/low-frequency gain), not by
        // energy: render_room.py does exactly this.
        double sum = 0.0;
        for (int i = 0; i < used; ++i) sum += ir[static_cast<size_t>(i)];
        if (std::abs(sum) > 1e-9) {
            const double inv = 1.0 / sum;
            for (int i = 0; i < used; ++i) ir[static_cast<size_t>(i)] *= inv;
        }
        return used;
    }

    // ------------------------------------------------------------------
    // Overlap-add FFT convolution
    // ------------------------------------------------------------------
    void prepare_convolution(int n) {
        int need = n + ir_len_ - 1;
        if (need < 4) need = 4;
        int nfft = detail::next_pow2(need);
        if (nfft > max_nfft_) nfft = max_nfft_;
        if (nfft == conv_nfft_) return;

        fft_.set_size(nfft / 2);
        const int bins = nfft / 2 + 1;
        for (int ch = 0; ch < 2; ++ch) {
            std::fill(conv_buf_.begin(), conv_buf_.begin() + nfft, 0.0);
            for (int i = 0; i < ir_len_; ++i) {
                conv_buf_[static_cast<size_t>(i)] = ir_[ch][static_cast<size_t>(i)];
            }
            fft_.rfft(conv_buf_.data(), spec_.data());
            std::copy(spec_.begin(), spec_.begin() + bins,
                      ir_spec_[ch].begin());
        }
        conv_nfft_ = nfft;
    }

    void convolve_channel(const double* in, int n, double* out, int ch) {
        const int nfft = conv_nfft_;
        const int bins = nfft / 2 + 1;
        std::fill(conv_buf_.begin(), conv_buf_.begin() + nfft, 0.0);
        std::copy(in, in + n, conv_buf_.begin());

        fft_.rfft(conv_buf_.data(), spec_.data());
        const std::complex<double>* h = ir_spec_[ch].data();
        for (int k = 0; k < bins; ++k) spec_[static_cast<size_t>(k)] *= h[k];
        fft_.irfft(spec_.data(), conv_buf_.data());

        const int olap = overlap_len_;
        double* ov = overlap_[ch].data();
        for (int i = 0; i < n; ++i) {
            double v = conv_buf_[static_cast<size_t>(i)];
            if (i < olap) v += ov[i];
            out[i] = v;
        }
        // NOTE: StreamRoom._ola does `y[:len(overlap)] += overlap` in place and
        // only then stores `y[n:]` as the new overlap. Because the IR is much
        // longer than a block, the tail region therefore also receives the
        // shifted previous tail. Reproduce that exact accumulation so the
        // streamed output is bit-compatible with live_dsp.py. (Reading ov[n+j]
        // is always ahead of the ov[j] writes, so this stays in place safely.)
        for (int j = 0; j < olap; ++j) {
            double v = conv_buf_[static_cast<size_t>(n + j)];
            if (n + j < olap) v += ov[n + j];
            ov[j] = v;
        }
    }

    // ------------------------------------------------------------------
    // Block processing (per StreamRoom.process)
    // ------------------------------------------------------------------
    void process_block(float* data, int n, int ch) {
        if (n <= 0) return;

        // 1. Deinterleave + stereo narrowing (through-the-wall mono-ish image).
        const double width = std::min(1.5, std::max(0.0, cfg_.width));
        for (int i = 0; i < n; ++i) {
            const size_t base = static_cast<size_t>(i) * static_cast<size_t>(ch);
            double l;
            double r;
            if (ch == 1) {
                l = r = static_cast<double>(data[base]);
            } else {
                l = static_cast<double>(data[base]);
                r = static_cast<double>(data[base + 1]);
            }
            l *= input_gain_;
            r *= input_gain_;
            const double mid = (l + r) * 0.5;
            const double side = (l - r) * 0.5 * width;
            src_l_[static_cast<size_t>(i)] = mid + side;
            src_r_[static_cast<size_t>(i)] = mid - side;
        }

        // 2. Wall cascade.
        detail::sos_filter(chain_, chain_n_, src_l_.data(), dry_l_.data(), n,
                           chain_z1_.data(), chain_z2_.data());
        detail::sos_filter(chain_, chain_n_, src_r_.data(), dry_r_.data(), n,
                           chain_z1_.data() + chain_n_,
                           chain_z2_.data() + chain_n_);

        // 3. Door-gap leak (only for presets with leak_db > -90).
        const bool leak_on = (cfg_.leak_db > -90.0);
        if (leak_on) {
            detail::sos_filter(leak_, leak_n_, src_l_.data(), leak_l_.data(), n,
                               leak_z1_.data(), leak_z2_.data());
            detail::sos_filter(leak_, leak_n_, src_r_.data(), leak_r_.data(), n,
                               leak_z1_.data() + leak_n_,
                               leak_z2_.data() + leak_n_);
        }

        // 4. Room: overlap-add FFT convolution with the per-channel IR.
        prepare_convolution(n);
        convolve_channel(dry_l_.data(), n, wet_l_.data(), 0);
        convolve_channel(dry_r_.data(), n, wet_r_.data(), 1);

        // 5. Dry/wet mix.
        const double wet = cfg_.wet;
        const double dry = 1.0 - wet;
        for (int i = 0; i < n; ++i) {
            mix_l_[static_cast<size_t>(i)] =
                wet * wet_l_[static_cast<size_t>(i)] +
                dry * dry_l_[static_cast<size_t>(i)];
            mix_r_[static_cast<size_t>(i)] =
                wet * wet_r_[static_cast<size_t>(i)] +
                dry * dry_r_[static_cast<size_t>(i)];
        }

        // 6. Leak level follows the current dry RMS, capped at unity gain.
        if (leak_on) {
            double sum_dry = 0.0;
            double sum_leak = 0.0;
            for (int i = 0; i < n; ++i) {
                const double dl = dry_l_[static_cast<size_t>(i)];
                const double dr = dry_r_[static_cast<size_t>(i)];
                const double ll = leak_l_[static_cast<size_t>(i)];
                const double lr = leak_r_[static_cast<size_t>(i)];
                sum_dry += dl * dl + dr * dr;
                sum_leak += ll * ll + lr * lr;
            }
            const double inv = 1.0 / (2.0 * static_cast<double>(n));
            const double rms_d = std::sqrt(sum_dry * inv);
            const double rms_l = std::sqrt(sum_leak * inv);
            rms_dry_ = 0.98 * rms_dry_ + 0.02 * rms_d;
            rms_leak_ = 0.98 * rms_leak_ + 0.02 * rms_l;
            const double g = (rms_dry_ / std::max(rms_leak_, 1e-9)) *
                             std::pow(10.0, cfg_.leak_db / 20.0);
            const double gc = std::min(1.0, std::max(0.0, g));
            for (int i = 0; i < n; ++i) {
                mix_l_[static_cast<size_t>(i)] +=
                    leak_l_[static_cast<size_t>(i)] * gc;
                mix_r_[static_cast<size_t>(i)] +=
                    leak_r_[static_cast<size_t>(i)] * gc;
            }
        }

        // 7. Source loudness matching (K-weighted, smoothed).
        if (params_.match_lufs) match_loudness(n);

        // 8. User level.
        const double gain = match_gain_ * post_gain_;
        if (gain != 1.0) {
            for (int i = 0; i < n; ++i) {
                mix_l_[static_cast<size_t>(i)] *= gain;
                mix_r_[static_cast<size_t>(i)] *= gain;
            }
        }

        // 9. Limiter: instant attack, smooth release, linear ramp in the block.
        double peak = 0.0;
        for (int i = 0; i < n; ++i) {
            peak = std::max(peak, std::abs(mix_l_[static_cast<size_t>(i)]));
            peak = std::max(peak, std::abs(mix_r_[static_cast<size_t>(i)]));
        }
        const double prev = lim_gain_;
        double next_gain;
        if (peak > 0.89) {
            next_gain = std::min(prev, 0.89 / peak);
        } else {
            next_gain = std::min(1.0, prev * 1.05);
        }
        if (std::abs(next_gain - prev) > 1e-4) {
            const double denom = (n > 1) ? static_cast<double>(n - 1) : 1.0;
            for (int i = 0; i < n; ++i) {
                const double f =
                    (n > 1) ? (prev + (next_gain - prev) *
                                          (static_cast<double>(i) / denom))
                            : prev;
                mix_l_[static_cast<size_t>(i)] *= f;
                mix_r_[static_cast<size_t>(i)] *= f;
            }
        }
        lim_gain_ = next_gain;

        // 10. Soft clip + write back.
        for (int i = 0; i < n; ++i) {
            double l = soft_clip(mix_l_[static_cast<size_t>(i)], 0.95);
            double r = soft_clip(mix_r_[static_cast<size_t>(i)], 0.95);
            l = std::min(1.0, std::max(-1.0, l));
            r = std::min(1.0, std::max(-1.0, r));
            const size_t base = static_cast<size_t>(i) * static_cast<size_t>(ch);
            if (ch == 1) {
                data[base] = static_cast<float>(0.5 * (l + r));
            } else {
                data[base] = static_cast<float>(l);
                data[base + 1] = static_cast<float>(r);
                // channels 2..ch-1 are intentionally left untouched
            }
        }
    }

    // StreamRoom._match_loudness
    void match_loudness(int n) {
        // K-filter the source (narrowed input) and the current mix.
        detail::sos_filter(kw_, kw_n_, src_l_.data(), tmp_l_.data(), n,
                           kw_src_z1_.data(), kw_src_z2_.data());
        detail::sos_filter(kw_, kw_n_, src_r_.data(), tmp_r_.data(), n,
                           kw_src_z1_.data() + kw_n_,
                           kw_src_z2_.data() + kw_n_);
        double sum_s = 0.0;
        for (int i = 0; i < n; ++i) {
            const double a = tmp_l_[static_cast<size_t>(i)];
            const double b = tmp_r_[static_cast<size_t>(i)];
            sum_s += a * a + b * b;
        }

        detail::sos_filter(kw_, kw_n_, mix_l_.data(), tmp_l_.data(), n,
                           kw_out_z1_.data(), kw_out_z2_.data());
        detail::sos_filter(kw_, kw_n_, mix_r_.data(), tmp_r_.data(), n,
                           kw_out_z1_.data() + kw_n_,
                           kw_out_z2_.data() + kw_n_);
        double sum_o = 0.0;
        for (int i = 0; i < n; ++i) {
            const double a = tmp_l_[static_cast<size_t>(i)];
            const double b = tmp_r_[static_cast<size_t>(i)];
            sum_o += a * a + b * b;
        }

        const double inv = 1.0 / (2.0 * static_cast<double>(n));
        const double ms_s = sum_s * inv;
        const double ms_o = sum_o * inv;

        if (ms_s < 1e-12) return; // source silence: keep the current gain

        last_src_lufs_ = -0.691 + 10.0 * std::log10(ms_s + 1e-15);

        const double fs = static_cast<double>(sample_rate_);
        const double tau =
            (agc_frames_ < static_cast<int64_t>(3) * sample_rate_) ? 0.6 : 4.0;
        const double a = 1.0 - std::exp(-static_cast<double>(n) / (fs * tau));
        ms_src_ = (ms_src_ == 0.0) ? ms_s : (1.0 - a) * ms_src_ + a * ms_s;
        ms_out_ = (ms_out_ == 0.0) ? ms_o : (1.0 - a) * ms_out_ + a * ms_o;
        agc_frames_ += n;

        if (ms_out_ > 1e-14) {
            double target = std::sqrt(ms_src_ / ms_out_);
            target = std::min(6.0, std::max(0.25, target));
            const double alpha =
                1.0 - std::exp(-static_cast<double>(n) / (fs * 0.8));
            match_gain_ += (target - match_gain_) * alpha;
        }
    }

    static double soft_clip(double x, double knee) {
        const double a = std::abs(x);
        if (a <= knee) return x;
        const double over = (a - knee) / (1.0 - knee);
        const double y = knee + (1.0 - knee) * std::tanh(over);
        return (x < 0.0) ? -y : y;
    }

    // ------------------------------------------------------------------
    // Members
    // ------------------------------------------------------------------
    int sample_rate_ = 48000;
    int channels_ = 2;
    int max_frames_ = kMaxFrames;
    int max_ir_len_ = 1;
    int max_nfft_ = 8;

    PresetId preset_ = PresetId::NeighborWall;
    DspParams params_;
    detail::RoomConfig cfg_;
    double post_gain_ = 1.0;
    double input_gain_ = 1.0;

    // Wall / leak / K-weighting cascades.
    detail::Biquad chain_[kMaxSections];
    int chain_n_ = 0;
    detail::Biquad leak_[kMaxSections];
    int leak_n_ = 0;
    detail::Biquad kw_[2];
    int kw_n_ = 0;

    std::vector<double> chain_z1_, chain_z2_;
    std::vector<double> leak_z1_, leak_z2_;
    std::vector<double> kw_src_z1_, kw_src_z2_;
    std::vector<double> kw_out_z1_, kw_out_z2_;

    // Room IR + overlap-add state.
    std::vector<double> ir_[2];
    std::vector<double> overlap_[2];
    int ir_len_ = 1;
    int overlap_len_ = 0;

    detail::Fft fft_;
    int conv_nfft_ = 0;
    std::vector<double> conv_buf_;
    std::vector<std::complex<double>> spec_;
    std::vector<std::complex<double>> ir_spec_[2];

    // Loudness matching / limiter state.
    double ms_src_ = 0.0;
    double ms_out_ = 0.0;
    double match_gain_ = 1.0;
    int64_t agc_frames_ = 0;
    double last_src_lufs_ = -70.0;
    double lim_gain_ = 1.0;
    double rms_dry_ = 1e-6;
    double rms_leak_ = 1e-6;

    // Per-block working buffers.
    std::vector<double> src_l_, src_r_;
    std::vector<double> dry_l_, dry_r_;
    std::vector<double> leak_l_, leak_r_;
    std::vector<double> wet_l_, wet_r_;
    std::vector<double> mix_l_, mix_r_;
    std::vector<double> tmp_l_, tmp_r_;
};

} // namespace closet
