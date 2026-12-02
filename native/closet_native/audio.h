#pragma once

#include "sessions.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../hook/dsp.hpp"

class ProcessCapture;
class WasapiRender;
class SampleRing;

enum class CaptureMode {
    Process = 0,  // WASAPI process loopback + 0.5% source volume
    Cable = 1,    // route the player to CABLE Input + process loopback
};

class NativeEngine {
public:
    NativeEngine();
    ~NativeEngine();

    NativeEngine(const NativeEngine&) = delete;
    NativeEngine& operator=(const NativeEngine&) = delete;

    bool Start(DWORD pid, const std::wstring& process_name, int preset_id,
               float level_db, CaptureMode mode, std::wstring& error);
    void Stop();
    void Update(int preset_id, float level_db);

    bool running() const { return running_.load(); }
    float source_lufs() const { return last_lufs_.load(); }
    unsigned long long captured_frames() const { return captured_frames_.load(); }
    unsigned long long processed_blocks() const { return processed_blocks_.load(); }
    std::wstring output_name() const { return output_name_; }
    std::wstring process_name() const { return process_name_; }
    std::wstring error() const { return error_; }
    int sample_rate() const { return sample_rate_; }
    CaptureMode mode() const { return mode_; }
    std::wstring cable_name() const { return cable_name_; }

private:
    void CaptureBlock(const float* data, UINT32 frames);
    void Watchdog();

    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
    std::atomic<float> last_lufs_{-70.0f};
    std::atomic<unsigned long long> captured_frames_{0};
    std::atomic<unsigned long long> processed_blocks_{0};
    std::wstring error_;
    std::wstring process_name_;
    std::wstring output_name_;
    int sample_rate_ = 48000;

    std::unique_ptr<closet::StreamRoomDsp> dsp_;
    std::mutex dsp_mutex_;
    std::vector<float> pending_;
    std::unique_ptr<SampleRing> ring_;
    std::unique_ptr<ProcessCapture> capture_;
    std::unique_ptr<WasapiRender> render_;
    std::thread watchdog_;

    std::vector<AudioSession> sessions_;
    DWORD pid_ = 0;
    float restore_volume_ = 1.0f;
    bool ducked_ = false;

    CaptureMode mode_ = CaptureMode::Process;
    std::wstring cable_id_;
    std::wstring cable_name_;
    std::wstring previous_route_;
    bool routed_ = false;
};
