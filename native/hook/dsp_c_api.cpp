#include "dsp.hpp"

#include <cstdint>

extern "C" {

__declspec(dllexport) void* __cdecl closet_dsp_create(int32_t sample_rate, int32_t channels, int32_t preset_id) {
    auto preset = static_cast<closet::PresetId>(preset_id);
    return new closet::StreamRoomDsp(sample_rate, channels, preset);
}

__declspec(dllexport) void __cdecl closet_dsp_destroy(void* handle) {
    delete static_cast<closet::StreamRoomDsp*>(handle);
}

__declspec(dllexport) void __cdecl closet_dsp_set_params(
    void* handle,
    int32_t preset_id,
    float level_db,
    int32_t enabled,
    int32_t match_lufs) {
    if (!handle) return;
    closet::DspParams p;
    p.preset = static_cast<closet::PresetId>(preset_id);
    p.level_db = level_db;
    p.enabled = (enabled != 0);
    p.match_lufs = (match_lufs != 0);
    static_cast<closet::StreamRoomDsp*>(handle)->set_params(p);
}

__declspec(dllexport) void __cdecl closet_dsp_set_input_gain_db(void* handle, float gain_db) {
    if (!handle) return;
    static_cast<closet::StreamRoomDsp*>(handle)->set_input_gain_db(static_cast<double>(gain_db));
}

__declspec(dllexport) void __cdecl closet_dsp_process_f32(
    void* handle,
    float* data,
    int32_t frames,
    int32_t channels) {
    if (!handle || !data || frames <= 0) return;
    static_cast<closet::StreamRoomDsp*>(handle)->process_interleaved_f32(data, frames, channels);
}

__declspec(dllexport) float __cdecl closet_dsp_last_src_lufs(void* handle) {
    if (!handle) return -70.0f;
    return static_cast<closet::StreamRoomDsp*>(handle)->last_src_lufs();
}

} // extern "C"
