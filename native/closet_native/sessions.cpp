#include "sessions.h"

#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring Lower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

bool IsClosetProcess(const std::wstring& name) {
    return Lower(name).find(L"closet") != std::wstring::npos;
}

ComPtr<IMMDevice> DefaultRenderDevice() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf())))) {
        return nullptr;
    }
    ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia,
                                                   device.GetAddressOf()))) {
        return nullptr;
    }
    return device;
}

std::wstring LocalAppDataPath() {
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (size == 0) return L".";
    std::wstring buffer(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), size);
    if (written == 0 || written >= size) return L".";
    buffer.resize(written);
    return buffer;
}

std::wstring StatePath() {
    std::filesystem::path dir = LocalAppDataPath();
    dir /= L"ClosetMusic";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return (dir / L"native_duck.txt").wstring();
}

}  // namespace

std::wstring ProcessName(DWORD pid) {
    if (pid == 0) return L"system";
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return L"pid " + std::to_wstring(pid);
    wchar_t path[4096] = {};
    DWORD size = static_cast<DWORD>(std::size(path));
    std::wstring name;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        name = std::filesystem::path(std::wstring(path, size)).filename().wstring();
    }
    CloseHandle(process);
    return name.empty() ? (L"pid " + std::to_wstring(pid)) : name;
}

std::vector<AudioSession> ListAudioSessions() {
    std::vector<AudioSession> result;
    ComPtr<IMMDevice> device = DefaultRenderDevice();
    if (!device) return result;

    ComPtr<IAudioSessionManager2> manager;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(manager.GetAddressOf())))) {
        return result;
    }

    ComPtr<IAudioSessionEnumerator> sessions;
    if (FAILED(manager->GetSessionEnumerator(sessions.GetAddressOf()))) return result;

    int count = 0;
    if (FAILED(sessions->GetCount(&count))) return result;

    const DWORD self = GetCurrentProcessId();
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> control;
        if (FAILED(sessions->GetSession(i, control.GetAddressOf()))) continue;

        ComPtr<IAudioSessionControl2> control2;
        if (FAILED(control.As(&control2))) continue;

        DWORD pid = 0;
        if (FAILED(control2->GetProcessId(&pid)) || pid == 0 || pid == self) continue;

        AudioSessionState state = AudioSessionStateExpired;
        control->GetState(&state);
        if (state == AudioSessionStateExpired) continue;

        AudioSession item;
        item.pid = pid;
        item.name = ProcessName(pid);
        if (item.name.empty() || IsClosetProcess(item.name)) continue;

        ComPtr<ISimpleAudioVolume> volume;
        if (SUCCEEDED(control.As(&volume))) {
            item.volume_iface = volume;
            volume->GetMasterVolume(&item.volume);
            BOOL muted = FALSE;
            volume->GetMute(&muted);
            item.muted = muted != FALSE;
        }

        ComPtr<IAudioMeterInformation> meter;
        if (SUCCEEDED(control.As(&meter))) {
            meter->GetPeakValue(&item.peak);
        }
        result.push_back(std::move(item));
    }

    std::sort(result.begin(), result.end(), [](const AudioSession& a, const AudioSession& b) {
        const bool a_quiet = a.peak <= 0.001f;
        const bool b_quiet = b.peak <= 0.001f;
        if (a_quiet != b_quiet) return !a_quiet;
        return a.name < b.name;
    });
    return result;
}

std::vector<AudioSession> FindAudioSessions(DWORD pid, const std::wstring& name) {
    const std::wstring target = Lower(name);
    std::vector<AudioSession> result;
    for (auto& session : ListAudioSessions()) {
        if (pid != 0) {
            if (session.pid == pid) result.push_back(std::move(session));
        } else if (!target.empty() && Lower(session.name) == target) {
            result.push_back(std::move(session));
        }
    }
    return result;
}

bool SetSessionVolume(const AudioSession& session, float volume) {
    if (!session.volume_iface) return false;
    const float clamped = std::max(0.001f, std::min(1.0f, volume));
    if (FAILED(session.volume_iface->SetMute(FALSE, nullptr))) return false;
    return SUCCEEDED(session.volume_iface->SetMasterVolume(clamped, nullptr));
}

std::wstring DefaultOutputName() {
    ComPtr<IMMDevice> device = DefaultRenderDevice();
    if (!device) return L"";
    ComPtr<IPropertyStore> store;
    if (FAILED(device->OpenPropertyStore(STGM_READ, store.GetAddressOf()))) return L"";
    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring name;
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
        value.vt == VT_LPWSTR && value.pwszVal) {
        name = value.pwszVal;
    }
    PropVariantClear(&value);
    return name;
}

bool RecoverDuckedVolume() {
    const std::wstring path = StatePath();
    std::wifstream in(path.c_str());
    if (!in) return false;

    std::wstring name;
    float volume = 1.0f;
    std::getline(in, name);
    in >> volume;
    in.close();

    if (name.empty()) {
        ClearDuckState();
        return false;
    }

    bool restored = false;
    for (auto& session : FindAudioSessions(0, name)) {
        if (session.volume <= 0.02f) {
            if (SetSessionVolume(session, volume > 0.02f ? volume : 1.0f)) restored = true;
        }
    }
    if (restored) ClearDuckState();
    return restored;
}

void SaveDuckState(const std::wstring& process_name, float volume) {
    std::wofstream out(StatePath().c_str(), std::ios::trunc);
    if (!out) return;
    out << process_name << L"\n" << volume << L"\n";
}

void ClearDuckState() {
    std::error_code ec;
    std::filesystem::remove(StatePath(), ec);
}
