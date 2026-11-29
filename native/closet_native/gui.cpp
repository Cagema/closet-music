#include "audio.h"
#include "sessions.h"
#include "updater.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "comctl32.lib")

int RunCliPublic(int argc, wchar_t** argv);

namespace {

constexpr int ID_SOURCE = 1001;
constexpr int ID_REFRESH = 1002;
constexpr int ID_PRESET = 1003;
constexpr int ID_LEVEL = 1004;
constexpr int ID_START = 1005;
constexpr int ID_STATUS = 1006;
constexpr int ID_HINT = 1007;
constexpr int ID_LEVEL_LABEL = 1008;
constexpr int ID_TITLE = 1009;
constexpr int ID_SUBTITLE = 1010;
constexpr int ID_UPDATE = 1011;
constexpr int TIMER_STATUS = 1;
constexpr UINT WM_APP_UPDATE_READY = WM_APP + 1;
constexpr UINT WM_APP_UPDATE_ERROR = WM_APP + 3;
constexpr UINT WM_APP_UPDATE_DONE = WM_APP + 4;

const wchar_t* kClassName = L"ClosetMusicNativeWindow";

struct AppState {
    NativeEngine engine;
    std::vector<AudioSession> sessions;
    HWND source = nullptr;
    HWND refresh = nullptr;
    HWND preset = nullptr;
    HWND level = nullptr;
    HWND level_label = nullptr;
    HWND start = nullptr;
    HWND status = nullptr;
    HWND hint = nullptr;
    HWND title = nullptr;
    HWND subtitle = nullptr;
    HWND update_button = nullptr;
    UpdateInfo update_info;
    bool update_ready = false;
    HFONT font = nullptr;
    HFONT title_font = nullptr;
    HBRUSH background = nullptr;
};

AppState* State(HWND hwnd) {
    return reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

void SetFont(HWND control, HFONT font) {
    SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
}

int SelectedPreset(HWND combo) {
    const int index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    if (index < 0) return 3;
    return static_cast<int>(SendMessageW(combo, CB_GETITEMDATA, index, 0));
}

DWORD SelectedPid(HWND combo) {
    const int index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    if (index < 0) return 0;
    return static_cast<DWORD>(SendMessageW(combo, CB_GETITEMDATA, index, 0));
}

void RefreshSources(AppState& app) {
    if (app.engine.running()) return;
    DWORD previous = SelectedPid(app.source);
    SendMessageW(app.source, CB_RESETCONTENT, 0, 0);
    app.sessions = ListAudioSessions();

    int selected = 0;
    for (const auto& session : app.sessions) {
        std::wstring label;
        if (session.peak > 0.001f) label += L"▶ ";
        label += session.name;
        if (session.name.rfind(L"pid ", 0) != 0) {
            label += L" (pid ";
            label += std::to_wstring(session.pid);
            label += L")";
        }
        const int index = static_cast<int>(
            SendMessageW(app.source, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(label.c_str())));
        SendMessageW(app.source, CB_SETITEMDATA, index, session.pid);
        if (session.pid == previous) selected = index;
    }

    if (app.sessions.empty()) {
        const int index = static_cast<int>(
            SendMessageW(app.source, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(L"— нет активных аудиосессий —")));
        SendMessageW(app.source, CB_SETITEMDATA, index, 0);
        selected = index;
        SetWindowTextW(app.hint, L"Включи музыку в плеере и нажми ↻.");
        EnableWindow(app.start, FALSE);
    } else {
        SetWindowTextW(app.hint, L"");
        EnableWindow(app.start, TRUE);
    }
    SendMessageW(app.source, CB_SETCURSEL, selected, 0);
}

void UpdateLevelLabel(AppState& app) {
    const int value = static_cast<int>(SendMessageW(app.level, TBM_GETPOS, 0, 0));
    wchar_t text[32];
    swprintf_s(text, L"%d дБ", value);
    SetWindowTextW(app.level_label, text);
    if (app.engine.running()) {
        app.engine.Update(SelectedPreset(app.preset), static_cast<float>(value));
    }
}

void ToggleEngine(HWND hwnd, AppState& app) {
    if (app.engine.running()) {
        app.engine.Stop();
        SetWindowTextW(app.start, L"▶ Включить");
        SetWindowTextW(app.status, L"выключено");
        SetWindowTextW(app.hint, L"");
        EnableWindow(app.source, TRUE);
        EnableWindow(app.refresh, TRUE);
        return;
    }

    const DWORD pid = SelectedPid(app.source);
    if (pid == 0) {
        MessageBoxW(hwnd, L"Выбери приложение. Если его нет — включи музыку и нажми ↻.",
                    L"Closet Music", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const int preset = SelectedPreset(app.preset);
    const float level = static_cast<float>(SendMessageW(app.level, TBM_GETPOS, 0, 0));

    std::wstring error;
    if (!app.engine.Start(pid, L"", preset, level, error)) {
        std::wstring message = L"Не удалось включить:\n\n" + error;
        MessageBoxW(hwnd, message.c_str(), L"Closet Music", MB_OK | MB_ICONERROR);
        return;
    }

    SetWindowTextW(app.start, L"■ Выключить");
    EnableWindow(app.source, FALSE);
    EnableWindow(app.refresh, FALSE);
    wchar_t status[512];
    swprintf_s(status, L"%s → «%s»", app.engine.process_name().c_str(),
               app.engine.output_name().c_str());
    SetWindowTextW(app.status, status);
    SetWindowTextW(app.hint, L"Оригинал приглушён на −46 дБ, в колонках — только обработанный звук.");
}

void CreateControls(HWND hwnd, AppState& app) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    app.background = CreateSolidBrush(RGB(245, 245, 248));
    app.font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    app.title_font = CreateFontW(-28, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                                 L"Segoe UI Semibold");

    auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y,
                    int w, int h, int id) {
        HWND control = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w,
                                       h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       instance, nullptr);
        SetFont(control, app.font);
        return control;
    };

    app.title = make(L"STATIC", L"Музыка из соседней комнаты", SS_LEFT, 20, 16, 600, 32,
                     ID_TITLE);
    SetFont(app.title, app.title_font);

    app.subtitle = make(L"STATIC", L"Вечеринка в соседнем зале, а ты — в туалете, на кухне или за стеной.",
                        SS_LEFT, 20, 52, 700, 22, ID_SUBTITLE);

    make(L"STATIC", L"Приложение:", SS_LEFT, 20, 96, 100, 24, 0);
    app.source = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 120, 92, 520, 240,
                      ID_SOURCE);
    app.refresh = make(L"BUTTON", L"↻", BS_PUSHBUTTON, 650, 92, 40, 28, ID_REFRESH);

    make(L"STATIC", L"Помещение:", SS_LEFT, 20, 136, 100, 24, 0);
    app.preset = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 120, 132, 520, 240,
                      ID_PRESET);

    make(L"STATIC", L"Тише на:", SS_LEFT, 20, 176, 100, 24, 0);
    app.level = make(L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS, 120, 170, 420, 36,
                     ID_LEVEL);
    SendMessageW(app.level, TBM_SETRANGE, TRUE, MAKELPARAM(0, 18));
    SendMessageW(app.level, TBM_SETTICFREQ, 3, 0);
    SendMessageW(app.level, TBM_SETPOS, TRUE, 0);
    app.level_label = make(L"STATIC", L"0 дБ", SS_LEFT, 550, 176, 80, 24, ID_LEVEL_LABEL);

    app.start = make(L"BUTTON", L"▶ Включить", BS_PUSHBUTTON, 20, 224, 150, 36, ID_START);
    app.status = make(L"STATIC", L"выключено", SS_LEFT, 20, 280, 700, 24, ID_STATUS);
    app.hint = make(L"STATIC", L"", SS_LEFT, 20, 310, 700, 60, ID_HINT);
    app.update_button = make(L"BUTTON", L"", BS_PUSHBUTTON, 540, 365, 200, 30, ID_UPDATE);
    ShowWindow(app.update_button, SW_HIDE);

    const struct {
        int id;
        const wchar_t* label;
    } presets[] = {
        {0, L"bathroom — Туалет на вечеринке"},
        {1, L"kitchen — Кухня"},
        {2, L"hallway — Коридор"},
        {3, L"neighbor_wall — Сосед за стеной"},
        {4, L"club_toilet — Клуб, туалет"},
    };
    for (const auto& item : presets) {
        const int index = static_cast<int>(
            SendMessageW(app.preset, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(item.label)));
        SendMessageW(app.preset, CB_SETITEMDATA, index, item.id);
    }
    SendMessageW(app.preset, CB_SETCURSEL, 3, 0);

    RefreshSources(app);
    SetTimer(hwnd, TIMER_STATUS, 500, nullptr);

    if (app.sessions.empty()) EnableWindow(app.start, FALSE);

    std::thread([hwnd] {
        UpdateInfo info = CheckForUpdate(kAppVersion);
        if (info.available) {
            auto* copy = new UpdateInfo(info);
            if (!PostMessageW(hwnd, WM_APP_UPDATE_READY, 0,
                              reinterpret_cast<LPARAM>(copy))) {
                delete copy;
            }
        }
    }).detach();
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    AppState* app = State(hwnd);

    switch (message) {
        case WM_CREATE: {
            auto* created = static_cast<AppState*>(
                reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
            CreateControls(hwnd, *created);
            return 0;
        }
        case WM_COMMAND: {
            if (!app) break;
            const int id = LOWORD(wparam);
            if (id == ID_REFRESH && HIWORD(wparam) == BN_CLICKED) {
                RefreshSources(*app);
            } else if (id == ID_START && HIWORD(wparam) == BN_CLICKED) {
                ToggleEngine(hwnd, *app);
            } else if (id == ID_PRESET && HIWORD(wparam) == CBN_SELCHANGE &&
                       app->engine.running()) {
                const int level = static_cast<int>(SendMessageW(app->level, TBM_GETPOS, 0, 0));
                app->engine.Update(SelectedPreset(app->preset), static_cast<float>(level));
            } else if (id == ID_UPDATE && HIWORD(wparam) == BN_CLICKED &&
                       app->update_ready) {
                std::wstring question = L"Скачать версию " + app->update_info.version +
                                        L" и перезапустить приложение?";
                if (MessageBoxW(hwnd, question.c_str(), L"Closet Music",
                                MB_YESNO | MB_ICONQUESTION) != IDYES) {
                    return 0;
                }
                EnableWindow(app->update_button, FALSE);
                SetWindowTextW(app->update_button, L"Загрузка…");
                const UpdateInfo info = app->update_info;
                std::thread([hwnd, info] {
                    wchar_t temp[MAX_PATH] = {};
                    GetTempPathW(MAX_PATH, temp);
                    const std::wstring path = std::wstring(temp) + L"ClosetMusic_update.exe";
                    std::wstring error;
                    if (!DownloadUpdate(info, path, error)) {
                        PostMessageW(hwnd, WM_APP_UPDATE_ERROR, 0,
                                     reinterpret_cast<LPARAM>(new std::wstring(error)));
                        return;
                    }
                    if (!ApplyUpdate(path, error)) {
                        PostMessageW(hwnd, WM_APP_UPDATE_ERROR, 0,
                                     reinterpret_cast<LPARAM>(new std::wstring(error)));
                        return;
                    }
                    PostMessageW(hwnd, WM_APP_UPDATE_DONE, 0, 0);
                }).detach();
            }
            return 0;
        }
        case WM_HSCROLL: {
            if (app && reinterpret_cast<HWND>(lparam) == app->level) {
                UpdateLevelLabel(*app);
            }
            return 0;
        }
        case WM_TIMER: {
            if (app && wparam == TIMER_STATUS && app->engine.running()) {
                wchar_t status[512];
                swprintf_s(status, L"%s → «%s»   источник %.1f LUFS",
                           app->engine.process_name().c_str(),
                           app->engine.output_name().c_str(),
                           static_cast<double>(app->engine.source_lufs()));
                SetWindowTextW(app->status, status);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            if (app) {
                SetBkMode(reinterpret_cast<HDC>(wparam), TRANSPARENT);
                SetTextColor(reinterpret_cast<HDC>(wparam), RGB(40, 40, 46));
                return reinterpret_cast<LRESULT>(app->background);
            }
            break;
        }
        case WM_ERASEBKGND: {
            if (app) {
                RECT rect;
                GetClientRect(hwnd, &rect);
                FillRect(reinterpret_cast<HDC>(wparam), &rect, app->background);
                return 1;
            }
            break;
        }
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            info->ptMinTrackSize.x = 720;
            info->ptMinTrackSize.y = 420;
            return 0;
        }
        case WM_APP_UPDATE_READY: {
            std::unique_ptr<UpdateInfo> info(reinterpret_cast<UpdateInfo*>(lparam));
            if (app && info) {
                app->update_info = *info;
                app->update_ready = true;
                wchar_t text[160];
                swprintf_s(text, L"Обновить до %s", app->update_info.version.c_str());
                SetWindowTextW(app->update_button, text);
                ShowWindow(app->update_button, SW_SHOW);
            }
            return 0;
        }
        case WM_APP_UPDATE_ERROR: {
            std::unique_ptr<std::wstring> error(reinterpret_cast<std::wstring*>(lparam));
            if (app && error) {
                std::wstring text = L"Не удалось обновить:\n\n" + *error;
                MessageBoxW(hwnd, text.c_str(), L"Closet Music", MB_OK | MB_ICONERROR);
                EnableWindow(app->update_button, TRUE);
                if (app->update_ready) {
                    wchar_t label[160];
                    swprintf_s(label, L"Обновить до %s", app->update_info.version.c_str());
                    SetWindowTextW(app->update_button, label);
                }
            }
            return 0;
        }
        case WM_APP_UPDATE_DONE: {
            if (app) app->engine.Stop();
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_ENDSESSION: {
            if (app) app->engine.Stop();
            return 0;
        }
        case WM_CLOSE: {
            if (app) app->engine.Stop();
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            KillTimer(hwnd, TIMER_STATUS);
            PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int RunGui(HINSTANCE instance) {
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&controls);

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = WindowProc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (!cls.hIcon) cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    cls.hIconSm = cls.hIcon;
    cls.hbrBackground = nullptr;
    cls.lpszClassName = kClassName;
    if (!RegisterClassExW(&cls)) return 1;

    auto* app = new AppState();
    HWND hwnd = CreateWindowExW(0, kClassName, L"Closet Music — музыка из соседней комнаты",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 760, 430,
                                nullptr, nullptr, instance, app);
    if (!hwnd) {
        delete app;
        return 1;
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    if (app->font) DeleteObject(app->font);
    if (app->title_font) DeleteObject(app->title_font);
    if (app->background) DeleteObject(app->background);
    delete app;
    return static_cast<int>(message.wParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool cli = argc > 1;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--updated") == 0 || wcscmp(argv[i], L"--gui") == 0) {
            cli = false;
        }
    }
    if (cli) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
        FILE* stream = nullptr;
        freopen_s(&stream, "CONOUT$", "w", stdout);
        SetConsoleOutputCP(CP_UTF8);
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        if (cli) wprintf(L"CoInitializeEx failed: 0x%08X\n", hr);
        return 1;
    }

    CleanupOldVersion();
    RecoverDuckedVolume();
    int result = 0;
    if (cli) {
        result = RunCliPublic(argc, argv);
    } else {
        result = RunGui(instance);
    }

    CoUninitialize();
    if (argv) LocalFree(argv);
    return result;
}
