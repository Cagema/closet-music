#include "sessions.h"

#include <functiondiscoverykeys_devpkey.h>
#include <inspectable.h>
#include <roapi.h>
#include <winstring.h>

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

std::wstring RouteStatePath() {
    std::filesystem::path dir = LocalAppDataPath();
    dir /= L"ClosetMusic";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return (dir / L"native_route.txt").wstring();
}

// Undocumented, but this is the same WinRT factory used by the Windows
// "App volume and device preferences" page, EarTrumpet and SoundSwitch. Only
// the vtable slots that assign a per-app endpoint are declared.
struct __declspec(uuid("ab3d4648-e242-459f-b02f-541c70306324"))
IAudioPolicyConfigFactory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Reserved00() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved01() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved02() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved03() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved04() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved05() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved06() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved07() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved08() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved09() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved10() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved11() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved12() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved13() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved14() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved15() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved16() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved17() = 0;
    virtual HRESULT STDMETHODCALLTYPE Reserved18() = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPersistedDefaultAudioEndpoint(
        UINT32 process_id, int flow, int role, HSTRING device_id) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPersistedDefaultAudioEndpoint(
        UINT32 process_id, int flow, int role, HSTRING* device_id) = 0;
    virtual HRESULT STDMETHODCALLTYPE ClearAllPersistedApplicationDefaultEndpoints() = 0;
};

constexpr wchar_t kDevicePrefix[] = L"\\\\?\\SWD#MMDEVAPI#";
constexpr wchar_t kRenderSuffix[] = L"#{e6327cad-dcec-4949-ae8a-991e976a79d2}";

std::wstring PackDeviceId(const std::wstring& id) {
    if (id.find(L"SWD#MMDEVAPI#") != std::wstring::npos) return id;
    return std::wstring(kDevicePrefix) + id + kRenderSuffix;
}

std::wstring UnpackDeviceId(const std::wstring& packed) {
    std::wstring id = packed;
    const std::wstring marker = L"SWD#MMDEVAPI#";
    const size_t prefix = id.find(marker);
    if (prefix != std::wstring::npos) id.erase(0, prefix + marker.size());
    const size_t suffix = id.find(L"#{e6327cad");
    if (suffix != std::wstring::npos) id.erase(suffix);
    return id;
}

ComPtr<IAudioPolicyConfigFactory> PolicyFactory() {
    constexpr wchar_t kClassName[] = L"Windows.Media.Internal.AudioPolicyConfig";
    // The vtable is the same on all supported builds; only the IID changed.
    static const GUID kFactoryIids[] = {
        {0xab3d4648, 0xe242, 0x459f,
         {0xb0, 0x2f, 0x54, 0x1c, 0x70, 0x30, 0x63, 0x24}},  // 21H2+
        {0x2a59116d, 0x6c4f, 0x45e0,
         {0xa7, 0x4f, 0x70, 0x7e, 0x3f, 0xef, 0x92, 0x58}},  // pre-21H2
        {0x32aa8e18, 0x6496, 0x4e24,
         {0x9f, 0x94, 0xb8, 0x00, 0xe7, 0xec, 0xcc, 0x45}},  // 10.0.16299
    };

    HSTRING class_id = nullptr;
    if (FAILED(WindowsCreateString(kClassName, static_cast<UINT32>(std::size(kClassName) - 1),
                                   &class_id))) {
        return nullptr;
    }
    ComPtr<IAudioPolicyConfigFactory> result;
    for (const GUID& iid : kFactoryIids) {
        IUnknown* raw = nullptr;
        const HRESULT hr = RoGetActivationFactory(
            class_id, iid, reinterpret_cast<void**>(&raw));
        if (SUCCEEDED(hr) && raw) {
            result.Attach(reinterpret_cast<IAudioPolicyConfigFactory*>(raw));
            break;
        }
    }
    WindowsDeleteString(class_id);
    return result;
}

HRESULT ApplyEndpoint(DWORD pid, const std::wstring& device_id) {
    ComPtr<IAudioPolicyConfigFactory> factory = PolicyFactory();
    if (!factory) return E_NOINTERFACE;

    HSTRING hdevice = nullptr;
    if (!device_id.empty()) {
        if (FAILED(WindowsCreateString(device_id.c_str(),
                                       static_cast<UINT32>(device_id.size()), &hdevice))) {
            return E_INVALIDARG;
        }
    }

    HRESULT first_failure = S_OK;
    bool any_success = false;
    for (int role = 0; role < 3; ++role) {
        const HRESULT hr =
            factory->SetPersistedDefaultAudioEndpoint(pid, 0, role, hdevice);
        if (SUCCEEDED(hr)) {
            any_success = true;
        } else if (first_failure == S_OK) {
            first_failure = hr;
        }
    }
    if (hdevice) WindowsDeleteString(hdevice);
    return any_success ? S_OK : first_failure;
}

std::wstring EndpointFriendlyName(const ComPtr<IMMDevice>& device) {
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
    return EndpointFriendlyName(device);
}

std::vector<AudioEndpoint> ListRenderEndpoints() {
    std::vector<AudioEndpoint> result;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf())))) {
        return result;
    }
    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE,
                                              collection.GetAddressOf()))) {
        return result;
    }
    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) return result;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, device.GetAddressOf()))) continue;
        LPWSTR raw_id = nullptr;
        if (FAILED(device->GetId(&raw_id)) || !raw_id) continue;
        AudioEndpoint endpoint;
        endpoint.id = raw_id;
        CoTaskMemFree(raw_id);
        endpoint.name = EndpointFriendlyName(device);
        result.push_back(std::move(endpoint));
    }
    return result;
}

bool FindVirtualCable(AudioEndpoint& endpoint) {
    const auto devices = ListRenderEndpoints();
    const AudioEndpoint* fallback = nullptr;
    for (const auto& device : devices) {
        const std::wstring lower = Lower(device.name);
        if (lower.find(L"cable input") != std::wstring::npos ||
            (lower.find(L"cable") != std::wstring::npos &&
             lower.find(L"input") != std::wstring::npos)) {
            if (lower.find(L"16ch") != std::wstring::npos) {
                if (!fallback) fallback = &device;
                continue;
            }
            endpoint = device;
            return true;
        }
    }
    if (fallback) {
        endpoint = *fallback;
        return true;
    }
    return false;
}

bool GetProcessDefaultEndpoint(DWORD pid, std::wstring& device_id) {
    device_id.clear();
    ComPtr<IAudioPolicyConfigFactory> factory = PolicyFactory();
    if (!factory) return false;
    for (int role : {1, 0, 2}) {
        HSTRING value = nullptr;
        const HRESULT hr =
            factory->GetPersistedDefaultAudioEndpoint(pid, 0, role, &value);
        if (SUCCEEDED(hr) && value) {
            UINT32 length = 0;
            const wchar_t* raw = WindowsGetStringRawBuffer(value, &length);
            if (raw && length > 0) {
                device_id = UnpackDeviceId(std::wstring(raw, length));
            }
            WindowsDeleteString(value);
            if (!device_id.empty()) return true;
        } else if (value) {
            WindowsDeleteString(value);
        }
    }
    return false;
}

bool SetProcessDefaultEndpoint(DWORD pid, const std::wstring& device_id,
                               std::wstring& error) {
    if (device_id.empty()) {
        error = L"Пустой идентификатор устройства";
        return false;
    }
    const HRESULT hr = ApplyEndpoint(pid, PackDeviceId(device_id));
    if (FAILED(hr)) {
        wchar_t text[160];
        swprintf_s(text, L"Не удалось перевести плеер на кабель: 0x%08X", hr);
        error = text;
        return false;
    }
    return true;
}

bool ClearProcessDefaultEndpoint(DWORD pid, std::wstring& error) {
    const HRESULT hr = ApplyEndpoint(pid, L"");
    if (FAILED(hr)) {
        wchar_t text[160];
        swprintf_s(text, L"Не удалось вернуть плеер на динамики: 0x%08X", hr);
        error = text;
        return false;
    }
    return true;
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

bool RouteStateExists() {
    return GetFileAttributesW(RouteStatePath().c_str()) != INVALID_FILE_ATTRIBUTES;
}

void SaveRouteState(const std::wstring& process_name, DWORD pid,
                    const std::wstring& previous_device, DWORD owner_pid) {
    std::wofstream out(RouteStatePath().c_str(), std::ios::trunc);
    if (!out) return;
    out << process_name << L"\n"
        << pid << L"\n"
        << owner_pid << L"\n"
        << (previous_device.empty() ? L"-" : previous_device) << L"\n";
}

void ClearRouteState() {
    std::error_code ec;
    std::filesystem::remove(RouteStatePath(), ec);
}

bool RecoverRoutedEndpoint() {
    const std::wstring path = RouteStatePath();
    std::wifstream in(path.c_str());
    if (!in) return false;

    std::wstring name;
    DWORD pid = 0;
    DWORD owner_pid = 0;
    std::wstring previous;
    std::getline(in, name);
    in >> pid;
    in >> owner_pid;
    in >> previous;
    in.close();
    if (previous == L"-") previous.clear();

    if (name.empty() && pid == 0) {
        ClearRouteState();
        return false;
    }
    if (owner_pid != 0 && IsProcessAlive(owner_pid)) return false;

    std::vector<DWORD> targets;
    // The routed process may no longer appear on the default render device, so
    // always try the remembered PID first; the policy API knows the app's
    // persisted record on the cable endpoint.
    if (pid != 0 && IsProcessAlive(pid)) {
        const std::wstring live_name = ProcessName(pid);
        if (name.empty() || Lower(live_name) == Lower(name)) {
            targets.push_back(pid);
        }
    }
    for (const auto& session : FindAudioSessions(pid, L"")) {
        if (std::find(targets.begin(), targets.end(), session.pid) == targets.end()) {
            targets.push_back(session.pid);
        }
    }
    if (!name.empty()) {
        for (const auto& session : FindAudioSessions(0, name)) {
            if (std::find(targets.begin(), targets.end(), session.pid) == targets.end()) {
                targets.push_back(session.pid);
            }
        }
    }
    if (targets.empty()) return false;

    bool restored = false;
    for (DWORD target : targets) {
        std::wstring error;
        if (previous.empty()) {
            if (ClearProcessDefaultEndpoint(target, error)) restored = true;
        } else {
            if (SetProcessDefaultEndpoint(target, previous, error)) restored = true;
        }
    }
    if (restored) ClearRouteState();
    return restored;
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
