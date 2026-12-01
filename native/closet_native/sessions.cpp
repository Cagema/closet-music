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

bool IsProcessAlive(DWORD pid) {
    if (pid == 0) return false;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) {
        // Access denied usually means the process exists but is protected.
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    const DWORD wait = WaitForSingleObject(process, 0);
    CloseHandle(process);
    return wait == WAIT_TIMEOUT;
}

std::wstring ExePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length =
            GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return L"";
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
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
    DWORD owner_pid = 0;
    std::getline(in, name);
    in >> volume;
    in >> owner_pid;
    in.close();

    if (name.empty()) {
        ClearDuckState();
        return false;
    }
    // The app that ducked the source is still alive: it owns the current
    // state and will restore the volume itself. A second instance or the
    // watchdog must not touch it.
    if (owner_pid != 0 && IsProcessAlive(owner_pid)) return false;

    bool restored = false;
    bool still_ducked = false;
    for (auto& session : FindAudioSessions(0, name)) {
        if (session.volume <= 0.02f) {
            if (SetSessionVolume(session, volume > 0.02f ? volume : 1.0f)) {
                restored = true;
            } else {
                still_ducked = true;
            }
        }
    }
    if (restored || !still_ducked) ClearDuckState();
    return restored;
}

void SaveDuckState(const std::wstring& process_name, float volume, DWORD owner_pid) {
    std::wofstream out(StatePath().c_str(), std::ios::trunc);
    if (!out) return;
    out << process_name << L"\n" << volume << L"\n" << owner_pid << L"\n";
}

void ClearDuckState() {
    std::error_code ec;
    std::filesystem::remove(StatePath(), ec);
}

bool DuckStateExists() {
    return GetFileAttributesW(StatePath().c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool StartDuckWatchdog() {
    const std::wstring exe = ExePath();
    if (exe.empty()) return false;

    std::wstring command = L"\"" + exe + L"\" --watchdog " +
                          std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::wstring directory = std::filesystem::path(exe).parent_path().wstring();
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW,
                        nullptr, directory.c_str(), &startup, &process)) {
        return false;
    }
    if (process.hProcess) CloseHandle(process.hProcess);
    if (process.hThread) CloseHandle(process.hThread);
    return true;
}
