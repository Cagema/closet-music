#include "audio.h"
#include "sessions.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;

namespace {

constexpr wchar_t kProcessLoopbackDevice[] = L"VAD\\Process_Loopback";
constexpr float kDuckVolume = 0.005f;
constexpr float kDuckCompensationDb = 46.0206f;  // -20*log10(0.005)
constexpr int kBlockFrames = 4096;

class ActivationHandler
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          IActivateAudioInterfaceCompletionHandler,
                          FtmBase> {
public:
    ActivationHandler() { event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); }
    ~ActivationHandler() override {
        if (event_) CloseHandle(event_);
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(
        IActivateAudioInterfaceAsyncOperation* operation) override {
        HRESULT activate_hr = E_FAIL;
        ComPtr<IUnknown> activated;
        HRESULT hr = operation->GetActivateResult(&activate_hr, &activated);
        hr_ = SUCCEEDED(hr) ? activate_hr : hr;
        interface_ = activated;
        if (event_) SetEvent(event_);
        return S_OK;
    }

    bool Wait(DWORD milliseconds) const {
        return event_ && WaitForSingleObject(event_, milliseconds) == WAIT_OBJECT_0;
    }

    HRESULT result() const { return hr_; }
    ComPtr<IUnknown> activated_interface() const { return interface_; }

private:
    HANDLE event_ = nullptr;
    HRESULT hr_ = E_FAIL;
    ComPtr<IUnknown> interface_;
};

WAVEFORMATEXTENSIBLE FloatStereoFormat(int sample_rate) {
    WAVEFORMATEXTENSIBLE format{};
    format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    format.Format.nChannels = 2;
    format.Format.nSamplesPerSec = static_cast<DWORD>(sample_rate);
    format.Format.wBitsPerSample = 32;
    format.Format.nBlockAlign = 8;
    format.Format.nAvgBytesPerSec = static_cast<DWORD>(sample_rate) * 8;
    format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    format.Samples.wValidBitsPerSample = 32;
    format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    return format;
}

}  // namespace

class SampleRing {
public:
    explicit SampleRing(size_t frames) : buffer_(frames * 2, 0.0f), capacity_(frames) {}

    void Write(const float* source, size_t frames) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i < frames; ++i) {
            if (size_ == capacity_) {
                read_ = (read_ + 1) % capacity_;
                --size_;
            }
            buffer_[write_ * 2] = source[i * 2];
            buffer_[write_ * 2 + 1] = source[i * 2 + 1];
            write_ = (write_ + 1) % capacity_;
            ++size_;
        }
    }

    void Read(float* destination, size_t frames) {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t available = std::min(frames, size_);
        for (size_t i = 0; i < available; ++i) {
            destination[i * 2] = buffer_[read_ * 2];
            destination[i * 2 + 1] = buffer_[read_ * 2 + 1];
            read_ = (read_ + 1) % capacity_;
        }
        if (available < frames) {
            std::memset(destination + available * 2, 0,
                        (frames - available) * 2 * sizeof(float));
        }
        size_ -= available;
    }

private:
    std::mutex mutex_;
    std::vector<float> buffer_;
    size_t capacity_ = 0;
    size_t read_ = 0;
    size_t write_ = 0;
    size_t size_ = 0;
};

class ProcessCapture {
public:
    using Callback = std::function<void(const float*, UINT32)>;

    ProcessCapture(DWORD pid, int sample_rate, Callback callback)
        : pid_(pid), sample_rate_(sample_rate), callback_(std::move(callback)) {}

    ~ProcessCapture() { Stop(); }

    bool Start(std::wstring& error) {
        AUDIOCLIENT_ACTIVATION_PARAMS params{};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId = pid_;
        params.ProcessLoopbackParams.ProcessLoopbackMode =
            PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

        PROPVARIANT property;
        PropVariantInit(&property);
        property.vt = VT_BLOB;
        property.blob.cbSize = sizeof(params);
        auto* blob = static_cast<BYTE*>(CoTaskMemAlloc(sizeof(params)));
        if (!blob) {
            error = L"Недостаточно памяти для activation params";
            return false;
        }
        std::memcpy(blob, &params, sizeof(params));
        property.blob.pBlobData = blob;

        ComPtr<ActivationHandler> handler = Make<ActivationHandler>();
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        HRESULT hr = ActivateAudioInterfaceAsync(
            kProcessLoopbackDevice, __uuidof(IAudioClient), &property, handler.Get(),
            &operation);
        if (FAILED(hr)) {
            CoTaskMemFree(blob);
            wchar_t text[128];
            swprintf_s(text, L"ActivateAudioInterfaceAsync: 0x%08X", hr);
            error = text;
            return false;
        }
        if (!handler->Wait(5000)) {
            // The async activation may still be running and reading the blob.
            // Leaking 12 bytes is safer than a use-after-free here.
            error = L"Активация process loopback: таймаут";
            return false;
        }
        CoTaskMemFree(blob);
        if (FAILED(handler->result())) {
            wchar_t text[128];
            swprintf_s(text, L"Активация process loopback: 0x%08X", handler->result());
            error = text;
            return false;
        }
        if (FAILED(handler->activated_interface().As(&client_))) {
            error = L"Не удалось получить IAudioClient";
            return false;
        }

        WAVEFORMATEXTENSIBLE format = FloatStereoFormat(sample_rate_);
        hr = client_->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
            0, 0, &format.Format, nullptr);
        if (FAILED(hr)) {
            wchar_t text[128];
            swprintf_s(text, L"IAudioClient::Initialize (capture): 0x%08X", hr);
            error = text;
            return false;
        }

        hr = client_->GetService(IID_PPV_ARGS(capture_.GetAddressOf()));
        if (FAILED(hr)) {
            wchar_t text[128];
            swprintf_s(text, L"IAudioCaptureClient: 0x%08X", hr);
            error = text;
            return false;
        }

        hr = client_->Start();
        if (FAILED(hr)) {
            wchar_t text[128];
            swprintf_s(text, L"IAudioClient::Start (capture): 0x%08X", hr);
            error = text;
            return false;
        }

        stop_ = false;
        thread_ = std::thread([this] { Run(); });
        return true;
    }

    void Stop() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (client_) {
            client_->Stop();
            client_.Reset();
        }
        capture_.Reset();
    }

private:
    void Run() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) return;
        std::vector<float> silence(kBlockFrames * 2, 0.0f);
        while (!stop_) {
            UINT32 packet = 0;
            HRESULT hr = capture_->GetNextPacketSize(&packet);
            if (FAILED(hr)) break;

            bool got_data = false;
            while (packet > 0 && !stop_) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = capture_->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if (FAILED(hr)) break;
                if (frames > 0) {
                    if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                        UINT32 remaining = frames;
                        while (remaining > 0) {
                            const UINT32 chunk = std::min<UINT32>(remaining, kBlockFrames);
                            callback_(silence.data(), chunk);
                            remaining -= chunk;
                        }
                    } else if (data) {
                        callback_(reinterpret_cast<const float*>(data), frames);
                    }
                    got_data = true;
                }
                capture_->ReleaseBuffer(frames);
                if (FAILED(capture_->GetNextPacketSize(&packet))) break;
            }
            if (!got_data) Sleep(4);
        }
        if (SUCCEEDED(com)) CoUninitialize();
    }

    DWORD pid_ = 0;    int sample_rate_ = 48000;
    Callback callback_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
};

class WasapiRender {
public:
    using Callback = std::function<void(float*, UINT32)>;

    explicit WasapiRender(Callback callback) : callback_(std::move(callback)) {}
    ~WasapiRender() { Stop(); }

    bool Start(std::wstring& error) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(enumerator.GetAddressOf()));
        if (FAILED(hr)) {
            error = L"MMDeviceEnumerator недоступен";
            return false;
        }

        ComPtr<IMMDevice> device;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.GetAddressOf());
        if (FAILED(hr)) {
            error = L"Не найдено устройство вывода";
            return false;
        }

        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(client_.GetAddressOf()));
        if (FAILED(hr)) {
            error = L"IAudioClient (render) недоступен";
            return false;
        }

        WAVEFORMATEX* mix = nullptr;
        hr = client_->GetMixFormat(&mix);
        if (FAILED(hr) || !mix) {
            error = L"GetMixFormat не удался";
            return false;
        }
        const bool is_float =
            mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
            (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= 22 &&
             reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat ==
                 KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        if (mix->nChannels != 2 || mix->wBitsPerSample != 32 || !is_float) {
            CoTaskMemFree(mix);
            error = L"Устройство вывода должно быть stereo float32";
            return false;
        }
        sample_rate_ = static_cast<int>(mix->nSamplesPerSec);

        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event_) {
            CoTaskMemFree(mix);
            error = L"Не удалось создать событие рендера";
            return false;
        }

        hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200000, 0, mix,
                                 nullptr);
        CoTaskMemFree(mix);
        if (FAILED(hr)) {
            swprintf_s(error_buffer_, L"IAudioClient::Initialize (render): 0x%08X", hr);
            error = error_buffer_;
            return false;
        }

        hr = client_->SetEventHandle(event_);
        if (FAILED(hr)) {
            error = L"SetEventHandle не удался";
            return false;
        }
        hr = client_->GetService(IID_PPV_ARGS(render_client_.GetAddressOf()));
        if (FAILED(hr)) {
            error = L"IAudioRenderClient недоступен";
            return false;
        }
        hr = client_->GetBufferSize(&buffer_frames_);
        if (FAILED(hr)) {
            error = L"GetBufferSize не удался";
            return false;
        }
        hr = client_->Start();
        if (FAILED(hr)) {
            error = L"IAudioClient::Start (render) не удался";
            return false;
        }

        stop_ = false;
        thread_ = std::thread([this] { Run(); });
        return true;
    }

    void Stop() {
        stop_ = true;
        if (event_) SetEvent(event_);
        if (thread_.joinable()) thread_.join();
        if (client_) {
            client_->Stop();
            client_.Reset();
        }
        render_client_.Reset();
        if (event_) {
            CloseHandle(event_);
            event_ = nullptr;
        }
    }

    int sample_rate() const { return sample_rate_; }

private:
    void Run() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) return;
        DWORD task_index = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
        while (!stop_) {
            DWORD wait = WaitForSingleObject(event_, 200);
            if (wait != WAIT_OBJECT_0) continue;

            UINT32 padding = 0;
            if (FAILED(client_->GetCurrentPadding(&padding))) break;
            UINT32 available = buffer_frames_ > padding ? buffer_frames_ - padding : 0;
            if (available == 0) continue;

            BYTE* data = nullptr;
            if (FAILED(render_client_->GetBuffer(available, &data)) || !data) break;
            callback_(reinterpret_cast<float*>(data), available);
            render_client_->ReleaseBuffer(available, 0);
        }
        if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
        if (SUCCEEDED(com)) CoUninitialize();
    }

    Callback callback_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioRenderClient> render_client_;
    HANDLE event_ = nullptr;
    UINT32 buffer_frames_ = 0;
    int sample_rate_ = 48000;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    wchar_t error_buffer_[160] = {};
};

NativeEngine::NativeEngine() = default;

NativeEngine::~NativeEngine() { Stop(); }

bool NativeEngine::Start(DWORD pid, const std::wstring& process_name, int preset_id,
                         float level_db, CaptureMode mode, std::wstring& error) {
    Stop();
    mode_ = mode;
    error_.clear();
    process_name_ = process_name;
    pid_ = pid;
    last_lufs_.store(-70.0f);
    captured_frames_.store(0);
    processed_blocks_.store(0);
    pending_.clear();
    cable_id_.clear();
    cable_name_.clear();
    previous_route_.clear();
    routed_ = false;

    sessions_ = FindAudioSessions(pid, process_name);
    if (sessions_.empty()) {
        error = L"Аудиосессия процесса не найдена";
        return false;
    }
    if (process_name_.empty()) process_name_ = sessions_.front().name;

    if (mode_ == CaptureMode::Cable) {
        AudioEndpoint cable;
        if (!FindVirtualCable(cable)) {
            error = L"Виртуальный кабель VB-Cable не найден.\n\n"
                    L"Установите его с официального сайта vb-audio.com/Cable "
                    L"или выберите способ «Перехват».";
            return false;
        }
        cable_id_ = cable.id;
        cable_name_ = cable.name;
        GetProcessDefaultEndpoint(pid_, previous_route_);
        // If a previous run left the app on the cable, restoring that endpoint
        // would leave it silent; treat it as "no override" and clear on stop.
        if (previous_route_ == cable_id_) previous_route_.clear();
        SaveRouteState(process_name_, pid_, previous_route_, GetCurrentProcessId());
        if (!SetProcessDefaultEndpoint(pid_, cable_id_, error)) {
            ClearRouteState();
            cable_id_.clear();
            cable_name_.clear();
            return false;
        }
        routed_ = true;
    } else {
        restore_volume_ = 0.0f;
        for (const auto& session : sessions_) {
            restore_volume_ = std::max(restore_volume_, session.volume);
        }
        if (restore_volume_ <= 0.02f) restore_volume_ = 1.0f;
        SaveDuckState(process_name_, restore_volume_, GetCurrentProcessId());

        int ducked = 0;
        for (const auto& session : sessions_) {
            if (SetSessionVolume(session, kDuckVolume)) ++ducked;
        }
        if (ducked == 0) {
            ClearDuckState();
            error = L"Не удалось приглушить аудиосессию";
            return false;
        }
        ducked_ = true;
    }
    StartDuckWatchdog();

    ring_ = std::make_unique<SampleRing>(16384);
    render_ = std::make_unique<WasapiRender>(
        [this](float* data, UINT32 frames) { ring_->Read(data, frames); });
    if (!render_->Start(error)) {
        Stop();
        return false;
    }
    sample_rate_ = render_->sample_rate();
    output_name_ = DefaultOutputName();

    dsp_ = std::make_unique<closet::StreamRoomDsp>(
        sample_rate_, 2, static_cast<closet::PresetId>(preset_id));
    dsp_->set_input_gain_db(mode_ == CaptureMode::Cable ? 0.0f : kDuckCompensationDb);
    dsp_->set_params({static_cast<closet::PresetId>(preset_id), level_db,
                      true, true});

    capture_ = std::make_unique<ProcessCapture>(
        pid, sample_rate_,
        [this](const float* data, UINT32 frames) { CaptureBlock(data, frames); });
    if (!capture_->Start(error)) {
        Stop();
        return false;
    }

    stop_ = false;
    running_ = true;
    watchdog_ = std::thread([this] { Watchdog(); });
    return true;
}

void NativeEngine::Stop() {
    stop_ = true;
    running_ = false;

    if (capture_) {
        capture_->Stop();
        capture_.reset();
    }
    if (render_) {
        render_->Stop();
        render_.reset();
    }
    if (watchdog_.joinable()) watchdog_.join();

    if (ducked_) {
        bool restored = false;
        for (const auto& session : sessions_) {
            if (SetSessionVolume(session, restore_volume_)) restored = true;
        }
        if (!restored) {
            for (const auto& session : FindAudioSessions(pid_, process_name_)) {
                if (SetSessionVolume(session, restore_volume_)) restored = true;
            }
        }
        if (restored) ClearDuckState();
        ducked_ = false;
    }

    if (routed_) {
        std::wstring error;
        bool restored = false;
        if (previous_route_.empty()) {
            restored = ClearProcessDefaultEndpoint(pid_, error);
        } else {
            restored = SetProcessDefaultEndpoint(pid_, previous_route_, error);
        }
        if (restored) {
            ClearRouteState();
        } else {
            // The player may already be gone. Let the next launch or the
            // watchdog retry instead of leaving this process as the owner.
            SaveRouteState(process_name_, pid_, previous_route_, 0);
        }
        routed_ = false;
    }

    {
        std::lock_guard<std::mutex> lock(dsp_mutex_);
        dsp_.reset();
    }
    ring_.reset();
    sessions_.clear();
    pending_.clear();
    cable_id_.clear();
    cable_name_.clear();
    previous_route_.clear();
}

void NativeEngine::Update(int preset_id, float level_db) {
    std::lock_guard<std::mutex> lock(dsp_mutex_);
    if (dsp_) {
        dsp_->set_params({static_cast<closet::PresetId>(preset_id), level_db,
                          true, true});
    }
}

void NativeEngine::CaptureBlock(const float* data, UINT32 frames) {
    if (!data || frames == 0) return;
    captured_frames_ += frames;
    pending_.insert(pending_.end(), data, data + frames * 2);

    const size_t block_samples = static_cast<size_t>(kBlockFrames) * 2;
    size_t offset = 0;
    while (pending_.size() - offset >= block_samples) {
        {
            std::lock_guard<std::mutex> lock(dsp_mutex_);
            if (dsp_) {
                dsp_->process_interleaved_f32(pending_.data() + offset, kBlockFrames, 2);
                last_lufs_.store(static_cast<float>(dsp_->last_src_lufs()));
            }
        }
        if (ring_) ring_->Write(pending_.data() + offset, kBlockFrames);
        ++processed_blocks_;
        offset += block_samples;
    }
    if (offset > 0) pending_.erase(pending_.begin(), pending_.begin() + offset);
}

void NativeEngine::Watchdog() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    int tick = 0;
    while (!stop_) {
        ++tick;
        if (mode_ == CaptureMode::Cable) {
            if (tick % 8 == 0 && routed_ && !cable_id_.empty()) {
                std::wstring current;
                if (!GetProcessDefaultEndpoint(pid_, current) ||
                    current != cable_id_) {
                    std::wstring ignored;
                    SetProcessDefaultEndpoint(pid_, cable_id_, ignored);
                }
            }
        } else {
            if (tick % 8 == 0) {
                auto fresh = FindAudioSessions(pid_, process_name_);
                if (!fresh.empty()) sessions_ = std::move(fresh);
            }
            for (const auto& session : sessions_) {
                if (!session.volume_iface) continue;
                float volume = 1.0f;
                if (SUCCEEDED(session.volume_iface->GetMasterVolume(&volume)) &&
                    std::abs(volume - kDuckVolume) > 0.001f) {
                    SetSessionVolume(session, kDuckVolume);
                }
            }
        }
        for (int i = 0; i < 10 && !stop_; ++i) Sleep(50);
    }
    if (SUCCEEDED(com)) CoUninitialize();
}
