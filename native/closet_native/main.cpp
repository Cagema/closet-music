#include "audio.h"
#include "sessions.h"
#include "updater.h"

#include <windows.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

const wchar_t* PresetName(int id) {
    switch (id) {
        case 0: return L"bathroom";
        case 1: return L"kitchen";
        case 2: return L"hallway";
        case 3: return L"neighbor_wall";
        case 4: return L"club_toilet";
        default: return L"neighbor_wall";
    }
}

int PresetId(const std::wstring& name) {
    if (name == L"bathroom") return 0;
    if (name == L"kitchen") return 1;
    if (name == L"hallway") return 2;
    if (name == L"club_toilet") return 4;
    return 3;
}

void PrintSessions() {
    auto sessions = ListAudioSessions();
    wprintf(L"%7s  %-32s %7s  %-5s %8s\n", L"PID", L"процесс", L"громк.", L"mute", L"peak");
    for (const auto& s : sessions) {
        wprintf(L"%7lu  %-32s %7.2f  %-5s %8.4f\n", s.pid, s.name.c_str(), s.volume,
                s.muted ? L"да" : L"", s.peak);
    }
}

int RunCli(int argc, wchar_t** argv) {
    DWORD pid = 0;
    std::wstring name;
    int preset = 4;
    float level = 0.0f;
    double seconds = 0.0;
    CaptureMode mode = CaptureMode::Process;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--list") {
            PrintSessions();
            return 0;
        }
        if (arg == L"--version") {
            wprintf(L"%s\n", kAppVersion);
            return 0;
        }
        if (arg == L"--check-update") {
            std::wstring current = kAppVersion;
            if (i + 1 < argc && argv[i + 1][0] != L'-') current = argv[++i];
            const UpdateInfo info = CheckForUpdate(current);
            wprintf(L"available=%d version=%s url=%s\n", info.available ? 1 : 0,
                    info.version.c_str(), info.exe_url.c_str());
            fflush(stdout);
            return 0;
        }
        if (arg == L"--apply-update" && i + 1 < argc) {
            std::wstring error;
            const bool ok = ApplyUpdate(argv[++i], error);
            wprintf(L"apply=%d error=%s\n", ok ? 1 : 0, error.c_str());
            return ok ? 0 : 1;
        }
        if (arg == L"--pid" && i + 1 < argc) pid = static_cast<DWORD>(_wtoi(argv[++i]));
        else if (arg == L"--name" && i + 1 < argc) name = argv[++i];
        else if (arg == L"--preset" && i + 1 < argc) preset = PresetId(argv[++i]);
        else if (arg == L"--level" && i + 1 < argc) level = static_cast<float>(_wtof(argv[++i]));
        else if (arg == L"--mode" && i + 1 < argc) {
            const std::wstring value = argv[++i];
            mode = value == L"cable" ? CaptureMode::Cable : CaptureMode::Process;
        }
        else if (arg == L"--seconds" && i + 1 < argc) seconds = _wtof(argv[++i]);
        else if (arg == L"--help" || arg == L"-h") {
            wprintf(L"usage: closet_native.exe [--list] [--pid N|--name NAME] "
                    L"[--preset bathroom|kitchen|hallway|neighbor_wall|club_toilet] "
                    L"[--level DB] [--mode process|cable] [--seconds N]\n");
            return 0;
        }
    }

    if (pid == 0 && name.empty()) {
        PrintSessions();
        wprintf(L"\nУкажи --pid или --name.\n");
        return 2;
    }

    NativeEngine engine;
    std::wstring error;
    if (!engine.Start(pid, name, preset, level, mode, error)) {
        wprintf(L"start failed: %s\n", error.c_str());
        return 1;
    }
    wprintf(L"playing %s -> %s (%d Hz), preset=%s, level=%.1f dB, mode=%s\n",
            engine.process_name().c_str(), engine.output_name().c_str(),
            engine.sample_rate(), PresetName(preset), level,
            mode == CaptureMode::Cable ? L"cable" : L"process");

    const auto started = std::chrono::steady_clock::now();
    while (engine.running()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const double elapsed = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - started).count();
        wprintf(L"\r%6.1f s  источник %6.1f LUFS", elapsed, engine.source_lufs());
        fflush(stdout);
        if (seconds > 0 && elapsed >= seconds) break;
    }
    wprintf(L"\n");
    engine.Stop();
    wprintf(L"stopped: captured %llu frames, %llu blocks, lufs %.1f\n",
            engine.captured_frames(), engine.processed_blocks(),
            static_cast<double>(engine.source_lufs()));
    return 0;
}

}  // namespace

int RunCliPublic(int argc, wchar_t** argv) {
    return RunCli(argc, argv);
}

int RunWatchdog(int argc, wchar_t** argv) {
    if (argc < 3) return 2;
    const DWORD parent_pid = static_cast<DWORD>(_wtoi(argv[2]));

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\ClosetMusicVolumeWatchdog");
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }

    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    if (!parent) {
        RecoverDuckedVolume();
        RecoverRoutedEndpoint();
        ReleaseMutex(mutex);
        CloseHandle(mutex);
        return 0;
    }

    for (;;) {
        const DWORD wait = WaitForSingleObject(parent, 1000);
        if (wait == WAIT_OBJECT_0) {
            RecoverDuckedVolume();
            RecoverRoutedEndpoint();
            break;
        }
        if (wait == WAIT_FAILED ||
            (!DuckStateExists() && !RouteStateExists())) {
            break;
        }
    }

    CloseHandle(parent);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}

#ifdef CLOSET_CLI
int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        wprintf(L"CoInitializeEx failed: 0x%08X\n", hr);
        return 1;
    }
    if (argc > 1 && wcscmp(argv[1], L"--watchdog") == 0) {
        const int watchdog_result = RunWatchdog(argc, argv);
        CoUninitialize();
        return watchdog_result;
    }
    CleanupOldVersion();
    int result = RunCli(argc, argv);
    CoUninitialize();
    return result;
}
#endif
