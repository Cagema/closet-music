#include "audio.h"
#include "sessions.h"
#include "updater.h"

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dwmapi.lib")

int RunCliPublic(int argc, wchar_t** argv);
int RunWatchdog(int argc, wchar_t** argv);

namespace {

constexpr wchar_t kClassName[] = L"ClosetMusicNativeWindow";
constexpr UINT WM_APP_UPDATE_READY = WM_APP + 1;
constexpr UINT WM_APP_UPDATE_ERROR = WM_APP + 3;
constexpr UINT WM_APP_UPDATE_DONE = WM_APP + 4;
constexpr UINT WM_APP_UPDATE_NONE = WM_APP + 5;
constexpr UINT_PTR TIMER_UI = 1;
constexpr UINT_PTR TIMER_UPDATE = 2;
constexpr UINT_PTR TIMER_CLEANUP = 3;

constexpr int kWindowW = 1040;
constexpr int kWindowH = 680;
constexpr int kPad = 24;
constexpr int kSideW = 240;
constexpr int kGap = 20;
constexpr int kRightX = kPad + kSideW + kGap;
constexpr int kLevelMin = -12;
constexpr int kLevelMax = 12;

COLORREF C(UINT32 rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

const COLORREF kBg = C(0x0E1013);
const COLORREF kInk = C(0xF2EADF);
const COLORREF kMuted = C(0xA79F93);
const COLORREF kDim = C(0x6F6A62);
const COLORREF kPanel = C(0x15181C);
const COLORREF kPanel2 = C(0x1B1F24);
const COLORREF kLine = C(0x282C30);
const COLORREF kAmber = C(0xD9A066);
const COLORREF kSage = C(0x7F9B92);
const COLORREF kRose = C(0xB97872);
const COLORREF kAmberSoft = C(0x25211A);
const COLORREF kHover = C(0x1C2024);
const COLORREF kWall = C(0x171A1F);
const COLORREF kWallGlow = C(0x1E1C18);

struct Gfx {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old_bitmap = nullptr;
    int width = 0;
    int height = 0;

    HFONT brand = nullptr;
    HFONT display = nullptr;
    HFONT body = nullptr;
    HFONT body_bold = nullptr;
    HFONT small_text = nullptr;
    HFONT tiny = nullptr;
    HFONT label = nullptr;
    HFONT button = nullptr;
    HFONT chip = nullptr;
    HFONT mono = nullptr;
    HFONT mono_small = nullptr;
    HFONT icon = nullptr;

    HBRUSH bg = nullptr;
    HBRUSH panel = nullptr;
    HBRUSH panel2 = nullptr;
    HBRUSH ink = nullptr;
    HBRUSH muted = nullptr;
    HBRUSH dim = nullptr;
    HBRUSH amber = nullptr;
    HBRUSH sage = nullptr;
    HBRUSH rose = nullptr;
    HBRUSH line = nullptr;
    HBRUSH amber_soft = nullptr;
    HBRUSH hover = nullptr;
    HBRUSH wall = nullptr;
    HBRUSH wall_glow = nullptr;
    HBRUSH white = nullptr;

    HPEN line_pen = nullptr;
    HPEN amber_pen = nullptr;
    HPEN muted_pen = nullptr;
    HPEN close_pen = nullptr;

    ~Gfx() { Destroy(); }

    void Destroy() {
        if (dc && old_bitmap) SelectObject(dc, old_bitmap);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        bitmap = nullptr;
        dc = nullptr;
        old_bitmap = nullptr;

        for (HFONT* font : {&brand, &display, &body, &body_bold, &small_text, &tiny, &label,
                            &button, &chip, &mono, &mono_small, &icon}) {
            if (*font) DeleteObject(*font);
            *font = nullptr;
        }
        for (HBRUSH* brush : {&bg, &panel, &panel2, &ink, &muted, &dim, &amber, &sage,
                              &rose, &line, &amber_soft, &hover, &wall, &wall_glow, &white}) {
            if (*brush) DeleteObject(*brush);
            *brush = nullptr;
        }
        for (HPEN* pen : {&line_pen, &amber_pen, &muted_pen, &close_pen}) {
            if (*pen) DeleteObject(*pen);
            *pen = nullptr;
        }
    }

    bool Create(HWND hwnd) {
        if (dc) return true;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        width = rc.right;
        height = rc.bottom;
        HDC screen = GetDC(hwnd);
        if (!screen) return false;
        dc = CreateCompatibleDC(screen);
        if (!dc) {
            ReleaseDC(hwnd, screen);
            return false;
        }
        bitmap = CreateCompatibleBitmap(screen, width, height);
        ReleaseDC(hwnd, screen);
        if (!bitmap) {
            DeleteDC(dc);
            dc = nullptr;
            return false;
        }
        old_bitmap = SelectObject(dc, bitmap);
        if (!old_bitmap || old_bitmap == HGDI_ERROR) {
            DeleteObject(bitmap);
            DeleteDC(dc);
            bitmap = nullptr;
            dc = nullptr;
            old_bitmap = nullptr;
            return false;
        }
        SetBkMode(dc, TRANSPARENT);

        auto font = [](int height, int weight, const wchar_t* family) {
            return CreateFontW(-height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, family);
        };
        brand = font(13, FW_SEMIBOLD, L"Segoe UI");
        display = font(31, FW_SEMIBOLD, L"Segoe UI");
        body = font(14, FW_NORMAL, L"Segoe UI");
        body_bold = font(14, FW_SEMIBOLD, L"Segoe UI");
        small_text = font(11, FW_NORMAL, L"Segoe UI");
        tiny = font(10, FW_NORMAL, L"Segoe UI");
        label = font(10, FW_SEMIBOLD, L"Segoe UI");
        button = font(14, FW_SEMIBOLD, L"Segoe UI");
        chip = font(11, FW_NORMAL, L"Segoe UI");
        mono = font(16, FW_NORMAL, L"Consolas");
        mono_small = font(10, FW_NORMAL, L"Consolas");
        icon = font(18, FW_SEMIBOLD, L"Segoe UI");

        auto brush = [](COLORREF color) { return CreateSolidBrush(color); };
        bg = brush(kBg);
        panel = brush(kPanel);
        panel2 = brush(kPanel2);
        ink = brush(kInk);
        muted = brush(kMuted);
        dim = brush(kDim);
        amber = brush(kAmber);
        sage = brush(kSage);
        rose = brush(kRose);
        line = brush(kLine);
        amber_soft = brush(kAmberSoft);
        hover = brush(kHover);
        wall = brush(kWall);
        wall_glow = brush(kWallGlow);
        white = brush(RGB(255, 255, 255));

        line_pen = CreatePen(PS_SOLID, 1, kLine);
        amber_pen = CreatePen(PS_SOLID, 1, kAmber);
        muted_pen = CreatePen(PS_SOLID, 1, kMuted);
        close_pen = CreatePen(PS_SOLID, 1, C(0x9A958C));
        return true;
    }
};

struct AppState {
    HWND hwnd = nullptr;
    NativeEngine engine;
    Gfx gfx;
    std::vector<AudioSession> sessions;
    int selected = -1;
    int preset = 4;
    int level = 0;
    int mode = 0;  // 0 = process loopback, 1 = virtual cable
    bool cable_available = false;
    std::wstring cable_name;
    bool dropdown = false;
    bool dragging = false;
    bool updating = false;
    bool update_ready = false;
    bool checking = false;
    UpdateInfo update_info;
    int hover = 0;
    int ui_tick = 0;
    std::wstring output_name;
};

std::wstring SettingsPath() {
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (size == 0) return L"";
    std::wstring buffer(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), size);
    if (written == 0 || written >= size) return L"";
    buffer.resize(written);
    std::filesystem::path dir = std::filesystem::path(buffer) / L"ClosetMusic";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return (dir / L"settings.ini").wstring();
}

void LoadSettings(AppState& app) {
    const std::wstring path = SettingsPath();
    if (path.empty()) return;
    wchar_t value[32] = {};
    GetPrivateProfileStringW(L"ui", L"preset", L"4", value, 32, path.c_str());
    const int preset = _wtoi(value);
    if (preset >= 0 && preset <= 4) app.preset = preset;
    GetPrivateProfileStringW(L"ui", L"level_db", L"0", value, 32, path.c_str());
    app.level = std::clamp(_wtoi(value), kLevelMin, kLevelMax);
    GetPrivateProfileStringW(L"ui", L"mode", L"0", value, 32, path.c_str());
    app.mode = _wtoi(value) == 1 ? 1 : 0;
}

void SaveSettings(const AppState& app) {
    const std::wstring path = SettingsPath();
    if (path.empty()) return;
    const std::wstring preset = std::to_wstring(app.preset);
    const std::wstring level = std::to_wstring(app.level);
    const std::wstring mode = std::to_wstring(app.mode);
    WritePrivateProfileStringW(L"ui", L"preset", preset.c_str(), path.c_str());
    WritePrivateProfileStringW(L"ui", L"level_db", level.c_str(), path.c_str());
    WritePrivateProfileStringW(L"ui", L"mode", mode.c_str(), path.c_str());
}

struct Layout {
    RECT source;
    RECT refresh;
    RECT presets[5];
    RECT modes[2];
    RECT slider;
    RECT play;
    RECT update;
    RECT wall;
};

Layout MakeLayout() {
    Layout r{};
    r.source = {kPad, 64, kPad + kSideW, 136};
    r.refresh = {kPad + kSideW - 30, 72, kPad + kSideW - 10, 92};
    for (int i = 0; i < 5; ++i) {
        const int y = 178 + i * 39;
        r.presets[i] = {kPad, y, kPad + kSideW, y + 34};
    }
    const int half = (kSideW - 8) / 2;
    r.modes[0] = {kPad, 406, kPad + half, 438};
    r.modes[1] = {kPad + half + 8, 406, kPad + kSideW, 438};
    r.slider = {kPad, 470, kPad + kSideW, 498};
    r.play = {kRightX, 506, kRightX + 168, 550};
    r.update = {kWindowW - 220, kWindowH - 52, kWindowW - kPad, kWindowH - 20};
    r.wall = {kRightX, 58, kWindowW - kPad, 488};
    return r;
}

bool InRect(int x, int y, const RECT& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

void Fill(HDC dc, const RECT& r, HBRUSH brush) {
    FillRect(dc, &r, brush);
}

void Round(HDC dc, const RECT& r, int radius, HBRUSH fill, HPEN border = nullptr) {
    HGDIOBJ old_brush = SelectObject(dc, fill);
    HGDIOBJ old_pen = SelectObject(dc, border ? border : GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
}

void Line(HDC dc, int x1, int y1, int x2, int y2, HPEN pen) {
    HGDIOBJ old = SelectObject(dc, pen);
    MoveToEx(dc, x1, y1, nullptr);
    LineTo(dc, x2, y2);
    SelectObject(dc, old);
}

void Text(HDC dc, const std::wstring& text, HFONT font, RECT r, COLORREF color,
          UINT flags = DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX) {
    HGDIOBJ old = SelectObject(dc, font);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &r, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

const struct PresetInfo {
    int id;
    const wchar_t* title;
    const wchar_t* subtitle;
} kPresets[] = {
    {4, L"Клуб", L"кафель и жесть"},
    {3, L"Сосед за стеной", L"максимальная изоляция"},
    {1, L"Кухня", L"ближе к залу"},
    {2, L"Коридор", L"дверь приоткрыта"},
    {0, L"Туалет", L"кафель, дверь закрыта"},
};

void DrawPresetGlyph(HDC dc, const RECT& r, int id, COLORREF color) {
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    HBRUSH brush = CreateSolidBrush(color);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 8, 8);
    const int x = r.left;
    const int y = r.top;
    switch (id) {
        case 0:
            for (int i = 1; i <= 3; ++i) {
                MoveToEx(dc, x + i * 4, y + 4, nullptr);
                LineTo(dc, x + i * 4, y + 14);
            }
            break;
        case 1:
            MoveToEx(dc, x + 4, y + 7, nullptr);
            LineTo(dc, x + 14, y + 7);
            MoveToEx(dc, x + 4, y + 12, nullptr);
            LineTo(dc, x + 12, y + 12);
            break;
        case 2:
            MoveToEx(dc, x + 4, y + 14, nullptr);
            LineTo(dc, x + 14, y + 4);
            break;
        case 3: {
            SelectObject(dc, brush);
            RECT bar{x + 7, y + 3, x + 11, y + 15};
            FillRect(dc, &bar, brush);
            SelectObject(dc, GetStockObject(NULL_BRUSH));
            break;
        }
        default:
            SelectObject(dc, brush);
            for (int yy = 5; yy <= 13; yy += 4) {
                for (int xx = 5; xx <= 13; xx += 4) {
                    Ellipse(dc, x + xx - 1, y + yy - 1, x + xx + 2, y + yy + 2);
                }
            }
            SelectObject(dc, GetStockObject(NULL_BRUSH));
            break;
    }
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
    DeleteObject(brush);
    DeleteObject(pen);
}

void DrawTitleBar(AppState& app) {
    HDC dc = app.gfx.dc;
    RECT bar{0, 0, kWindowW, 34};
    Fill(dc, bar, app.gfx.bg);
    Line(dc, 0, 34, kWindowW, 34, app.gfx.line_pen);
    Text(dc, L"CLOSET MUSIC", app.gfx.brand, {20, 8, 180, 26}, kInk);
    Text(dc, L"музыка из соседней комнаты", app.gfx.tiny, {150, 10, 420, 26}, kDim);
    Line(dc, kWindowW - 76, 17, kWindowW - 60, 17, app.gfx.close_pen);
    Line(dc, kWindowW - 39, 12, kWindowW - 29, 22, app.gfx.close_pen);
    Line(dc, kWindowW - 29, 12, kWindowW - 39, 22, app.gfx.close_pen);
}

void DrawSource(AppState& app, const Layout& l) {
    HDC dc = app.gfx.dc;
    Round(dc, l.source, 22, app.gfx.panel,
          app.hover == 2 ? app.gfx.amber_pen : app.gfx.line_pen);

    RECT icon{l.source.left + 12, l.source.top + 12, l.source.left + 52, l.source.top + 52};
    Round(dc, icon, 18, app.gfx.amber, nullptr);
    HGDIOBJ old = SelectObject(dc, app.gfx.rose);
    Ellipse(dc, icon.right - 28, icon.top - 8, icon.right + 16, icon.top + 36);
    SelectObject(dc, app.gfx.sage);
    Ellipse(dc, icon.left - 12, icon.bottom - 32, icon.left + 32, icon.bottom + 12);
    SelectObject(dc, old);

    std::wstring letter = L"?";
    if (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size())) {
        const std::wstring& name = app.sessions[app.selected].name;
        if (!name.empty()) letter = std::wstring(1, static_cast<wchar_t>(towupper(name[0])));
    }
    Text(dc, letter, app.gfx.icon, icon, C(0x171512),
         DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    Text(dc, L"ИСТОЧНИК", app.gfx.label,
         {l.source.left + 64, l.source.top + 8, l.source.right - 10, l.source.top + 22},
         kDim);
    std::wstring name = L"Нет источника";
    if (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size())) {
        name = app.sessions[app.selected].name;
    }
    Text(dc, name, app.gfx.body_bold,
         {l.source.left + 64, l.source.top + 23, l.source.right - 12, l.source.top + 42},
         kInk, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

    const int base = l.source.top + 48;
    const float peak = (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size()))
                           ? app.sessions[app.selected].peak
                           : 0.0f;
    for (int i = 0; i < 6; ++i) {
        const int h = 3 + static_cast<int>(6.0f * (0.35f + 0.65f * peak));
        RECT bar{l.source.left + 64 + i * 6, base - h, l.source.left + 67 + i * 6, base};
        Fill(dc, bar, app.gfx.sage);
    }

    Round(dc, l.refresh, 10, app.hover == 3 ? app.gfx.hover : app.gfx.panel2, nullptr);
    Text(dc, L"↻", app.gfx.button, l.refresh, app.hover == 3 ? kInk : kMuted,
         DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

void DrawSidebar(AppState& app, const Layout& l) {
    HDC dc = app.gfx.dc;
    DrawSource(app, l);
    Text(dc, L"КОМНАТА", app.gfx.label, {kPad, 155, kPad + kSideW, 170}, kDim);
    for (int i = 0; i < 5; ++i) {
        const PresetInfo& p = kPresets[i];
        const bool active = app.preset == p.id;
        const bool hovered = app.hover == 10 + i;
        Round(dc, l.presets[i], 16, active ? app.gfx.amber_soft
                                           : (hovered ? app.gfx.hover : app.gfx.panel),
              active ? app.gfx.amber_pen : app.gfx.line_pen);
        RECT glyph{l.presets[i].left + 10, l.presets[i].top + 8, l.presets[i].left + 28,
                   l.presets[i].top + 26};
        DrawPresetGlyph(dc, glyph, p.id, active ? kAmber : kMuted);
        Text(dc, p.title, app.gfx.body,
             {l.presets[i].left + 38, l.presets[i].top + 4, l.presets[i].right - 18,
              l.presets[i].top + 20},
             active ? kInk : kMuted, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        Text(dc, p.subtitle, app.gfx.tiny,
             {l.presets[i].left + 38, l.presets[i].top + 19, l.presets[i].right - 10,
              l.presets[i].top + 33},
             kDim, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        if (active) {
            HGDIOBJ old = SelectObject(dc, app.gfx.amber);
            Ellipse(dc, l.presets[i].right - 15, l.presets[i].top + 14,
                    l.presets[i].right - 9, l.presets[i].top + 20);
            SelectObject(dc, old);
        }
    }

    Text(dc, L"СПОСОБ", app.gfx.label, {kPad, 388, kPad + 120, 404}, kDim);
    for (int i = 0; i < 2; ++i) {
        const bool active = app.mode == i;
        const bool hovered = app.hover == 50 + i;
        Round(dc, l.modes[i], 14, active ? app.gfx.amber_soft
                                         : (hovered ? app.gfx.hover : app.gfx.panel),
              active ? app.gfx.amber_pen : app.gfx.line_pen);
        Text(dc, i == 0 ? L"Перехват" : L"Кабель", app.gfx.chip, l.modes[i],
             active ? kAmber : kMuted,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    Text(dc, L"ГРОМКОСТЬ", app.gfx.label, {kPad, 452, kPad + 120, 468}, kDim);
    wchar_t level[32];
    if (app.level > 0) {
        swprintf_s(level, L"+%d дБ", app.level);
    } else {
        swprintf_s(level, L"%d дБ", app.level);
    }
    Text(dc, level, app.gfx.small_text,
         {kPad + kSideW - 100, 450, kPad + kSideW, 468}, kInk,
         DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

    const int track_y = 484;
    const int zero_x = kPad + (0 - kLevelMin) * kSideW / (kLevelMax - kLevelMin);
    const int knob_x = kPad + (app.level - kLevelMin) * kSideW / (kLevelMax - kLevelMin);
    Line(dc, kPad, track_y, kPad + kSideW, track_y, app.gfx.muted_pen);
    Line(dc, zero_x, track_y - 5, zero_x, track_y + 5, app.gfx.muted_pen);
    if (knob_x >= zero_x) {
        Line(dc, zero_x, track_y, knob_x, track_y, app.gfx.amber_pen);
    } else {
        Line(dc, knob_x, track_y, zero_x, track_y, app.gfx.amber_pen);
    }
    HGDIOBJ old = SelectObject(dc, app.gfx.amber);
    Ellipse(dc, knob_x - 6, track_y - 6, knob_x + 6, track_y + 6);
    SelectObject(dc, old);

    if (app.mode == 1) {
        if (!app.cable_available) {
            Text(dc, L"VB-Cable не найден · установить", app.gfx.tiny,
                 {kPad, 500, kPad + kSideW, 516}, kAmber,
                 DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else {
            Text(dc, L"CABLE Input · DSP", app.gfx.tiny,
                 {kPad, 500, kPad + kSideW, 516}, kDim,
                 DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        }
    } else {
        Text(dc, L"0.5% оригинала · DSP", app.gfx.tiny,
             {kPad, 500, kPad + kSideW, 516}, kDim);
    }
    std::wstring version = app.checking ? L"проверяю…" : (L"v" + std::wstring(kAppVersion));
    if (!app.checking) version += L" · проверить";
    Text(dc, version, app.gfx.tiny, {kPad, 648, kPad + 180, 668},
         app.hover == 40 ? kInk : kDim);
}

void DrawWall(AppState& app, const Layout& l) {
    HDC dc = app.gfx.dc;
    Round(dc, l.wall, 28, app.gfx.wall, app.gfx.line_pen);

    int saved = SaveDC(dc);
    IntersectClipRect(dc, l.wall.left, l.wall.top, l.wall.right, l.wall.bottom);
    for (int i = 0; i < 3; ++i) {
        HGDIOBJ old_pen = SelectObject(dc, app.gfx.line_pen);
        HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, l.wall.right - 220 - i * 34, l.wall.top - 30 - i * 34,
                l.wall.right - 80 + i * 34, l.wall.top + 110 + i * 34);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
    }
    RestoreDC(dc, saved);

    Text(dc, L"ЗА СТЕНОЙ", app.gfx.label,
         {l.wall.left + 26, l.wall.top + 22, l.wall.right - 26, l.wall.top + 38}, kAmber);
    const wchar_t* lines[] = {L"Слышно только то,", L"что прошло", L"сквозь стену."};
    for (int i = 0; i < 3; ++i) {
        Text(dc, lines[i], app.gfx.display,
             {l.wall.left + 26, l.wall.top + 44 + i * 34, l.wall.left + 500,
              l.wall.top + 44 + i * 34 + 34},
             kInk, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    }

    const int chip_y = l.wall.top + 188;
    struct Chip { const wchar_t* text; int width; };
    const Chip process_chips[] = {
        {L"0.5% оригинала", 112}, {L"−46 дБ", 64}, {L"без кабеля", 88}};
    const Chip cable_chips[] = {
        {L"через кабель", 104}, {L"0% утечки", 84}, {L"авто", 52}};
    const Chip* chips = app.mode == 1 ? cable_chips : process_chips;
    int chip_x = l.wall.left + 26;
    for (int i = 0; i < 3; ++i) {
        RECT r{chip_x, chip_y, chip_x + chips[i].width, chip_y + 23};
        Round(dc, r, 22, i == 0 ? app.gfx.amber_soft : app.gfx.panel2,
              i == 0 ? app.gfx.amber_pen : app.gfx.line_pen);
        Text(dc, chips[i].text, app.gfx.chip, r, i == 0 ? kAmber : kMuted,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        chip_x += chips[i].width + 6;
    }

    const int base = l.wall.bottom - 28;
    const int start = l.wall.left + 26;
    const int width = l.wall.right - l.wall.left - 52;
    const int bars = 44;
    for (int i = 0; i < bars; ++i) {
        int h = 3;
        if (app.engine.running()) {
            const float envelope = 0.35f + 0.65f * std::fabs(std::sin(i * 0.71f + 0.8f));
            h = 5 + static_cast<int>(34.0f * envelope);
        }
        const int x = start + i * width / bars;
        RECT bar{x, base - h, x + 3, base};
        Fill(dc, bar, app.gfx.amber);
    }
}

void DrawMain(AppState& app, const Layout& l) {
    HDC dc = app.gfx.dc;
    Text(dc, L"СЕЙЧАС ИГРАЕТ", app.gfx.label, {kRightX, 42, kRightX + 200, 56}, kDim);
    if (app.engine.running()) {
        Text(dc, L"● LIVE", app.gfx.small_text, {l.wall.right - 120, 42, l.wall.right, 56}, kSage,
             DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    }
    DrawWall(app, l);

    const bool play_hover = app.hover == 1;
    Round(dc, l.play, 20, play_hover ? app.gfx.amber : app.gfx.ink, nullptr);
    Text(dc, app.engine.running() ? L"■ Выключить" : L"▶ Включить", app.gfx.button, l.play,
         C(0x171512), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    const int lufs_x = l.play.right + 24;
    const float lufs = app.engine.running() ? app.engine.source_lufs() : -70.0f;
    wchar_t value[32] = L"—";
    if (lufs > -60.0f) {
        if (swprintf_s(value, L"%.1f", static_cast<double>(lufs)) < 0) {
            wcscpy_s(value, L"—");
        }
        for (wchar_t* p = value; *p; ++p) {
            if (*p == L'-') *p = L'\u2212';
        }
    }
    Text(dc, value, app.gfx.mono, {lufs_x, 508, lufs_x + 90, 530}, kInk);
    Text(dc, L"LUFS источника", app.gfx.tiny, {lufs_x, 530, lufs_x + 120, 545}, kDim);

    const std::wstring out = app.output_name.empty() ? L"Динамики" : app.output_name;
    Text(dc, out, app.gfx.small_text, {l.wall.right - 280, 508, l.wall.right, 524}, kMuted,
         DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    wchar_t rate[32];
    swprintf_s(rate, L"%d кГц", app.engine.running() ? app.engine.sample_rate() : 48000);
    Text(dc, rate, app.gfx.small_text, {l.wall.right - 280, 524, l.wall.right, 540}, kDim,
         DT_RIGHT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

    if (app.update_ready || app.updating) {
        Round(dc, l.update, 16, app.hover == 20 ? app.gfx.amber_soft : app.gfx.panel2,
              app.gfx.amber_pen);
        std::wstring label = app.updating ? L"Загрузка…"
                                          : (L"Обновить до " + app.update_info.version);
        Text(dc, label, app.gfx.button, l.update, kAmber,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
}

void DrawDropdown(AppState& app, const Layout& l) {
    if (!app.dropdown) return;
    HDC dc = app.gfx.dc;
    const int count = std::min<int>(static_cast<int>(app.sessions.size()), 7);
    const int top = l.source.bottom + 4;
    const int height = 8 + (count > 0 ? count : 1) * 34;
    RECT panel{l.source.left, top, l.source.right, top + height};
    Round(dc, panel, 18, app.gfx.panel2, app.gfx.line_pen);
    if (count == 0) {
        Text(dc, L"Нет активных сессий", app.gfx.small_text,
             {panel.left + 12, panel.top + 8, panel.right - 12, panel.bottom - 8}, kDim);
        return;
    }
    for (int i = 0; i < count; ++i) {
        RECT row{panel.left + 4, panel.top + 4 + i * 34, panel.right - 4,
                 panel.top + 4 + i * 34 + 32};
        if (i == app.selected || app.hover == 100 + i) {
            Round(dc, row, 14, i == app.selected ? app.gfx.amber_soft : app.gfx.hover, nullptr);
        }
        std::wstring name = app.sessions[i].name;
        if (app.sessions[i].peak > 0.001f) name = L"▶ " + name;
        Text(dc, name, app.gfx.small_text,
             {row.left + 8, row.top + 2, row.right - 8, row.top + 18},
             i == app.selected ? kInk : kMuted,
             DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        wchar_t pid[32];
        swprintf_s(pid, L"pid %lu", app.sessions[i].pid);
        Text(dc, pid, app.gfx.mono_small,
             {row.left + 8, row.top + 17, row.right - 8, row.top + 31}, kDim);
    }
}

int HitTest(AppState& app, int x, int y) {
    const Layout l = MakeLayout();
    if (app.dropdown) {
        const int top = l.source.bottom + 4;
        const int count = std::min<int>(static_cast<int>(app.sessions.size()), 7);
        for (int i = 0; i < count; ++i) {
            RECT row{l.source.left + 4, top + 4 + i * 34, l.source.right - 4,
                     top + 4 + i * 34 + 32};
            if (InRect(x, y, row)) return 100 + i;
        }
        RECT panel{l.source.left, top, l.source.right,
                   top + 8 + (count ? count : 1) * 34};
        if (InRect(x, y, panel)) return 99;
    }
    if (app.update_ready || app.updating) {
        if (InRect(x, y, l.update)) return 20;
    }
    if (InRect(x, y, l.play)) return 1;
    if (InRect(x, y, l.refresh)) return 3;
    if (InRect(x, y, l.source)) return 2;
    for (int i = 0; i < 5; ++i) {
        if (InRect(x, y, l.presets[i])) return 10 + i;
    }
    for (int i = 0; i < 2; ++i) {
        if (InRect(x, y, l.modes[i])) return 50 + i;
    }
    if (app.mode == 1 && !app.cable_available &&
        InRect(x, y, {kPad, 500, kPad + kSideW, 518})) {
        return 52;
    }
    if (InRect(x, y, l.slider)) return 30;
    if (!app.updating && InRect(x, y, {kPad, 648, kPad + 180, 668})) {
        return 40;
    }
    return 0;
}

void RefreshSources(AppState& app) {
    const DWORD previous = (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size()))
                               ? app.sessions[app.selected].pid
                               : 0;
    AudioSession previous_session;
    const bool had_previous =
        previous != 0 && app.selected >= 0 &&
        app.selected < static_cast<int>(app.sessions.size());
    if (had_previous) previous_session = app.sessions[app.selected];

    app.sessions = ListAudioSessions();
    // While the cable mode is active the player's session lives on CABLE
    // Input, not on the default speakers. Keep it in the list so the UI does
    // not lose the selected source when the user refreshes.
    if (had_previous && app.engine.running()) {
        const bool found = std::any_of(
            app.sessions.begin(), app.sessions.end(),
            [previous](const AudioSession& s) { return s.pid == previous; });
        if (!found) app.sessions.insert(app.sessions.begin(), previous_session);
    }
    app.selected = app.sessions.empty() ? -1 : 0;
    for (int i = 0; i < static_cast<int>(app.sessions.size()); ++i) {
        if (app.sessions[i].pid == previous) {
            app.selected = i;
            break;
        }
    }
}

void UpdateLevel(AppState& app, int x) {
    const float t = std::clamp(static_cast<float>(x - kPad) / kSideW, 0.0f, 1.0f);
    app.level = static_cast<int>(std::lround(
        kLevelMin + t * static_cast<float>(kLevelMax - kLevelMin)));
    if (app.engine.running()) app.engine.Update(app.preset, static_cast<float>(app.level));
}

void RefreshCableAvailability(AppState& app) {
    AudioEndpoint endpoint;
    app.cable_available = FindVirtualCable(endpoint);
    app.cable_name = app.cable_available ? endpoint.name : L"";
}

void StartEngine(AppState& app);

void OpenCablePage() {
    ShellExecuteW(nullptr, L"open", L"https://vb-audio.com/Cable/", nullptr, nullptr,
                  SW_SHOWNORMAL);
}

bool OfferCableInstall(HWND hwnd) {
    const int answer = MessageBoxW(
        hwnd,
        L"Виртуальный кабель VB-Cable не установлен.\n\n"
        L"Открыть официальный сайт VB-Audio? После установки перезапустите "
        L"Closet Music.\n\n"
        L"Без кабеля можно пользоваться способом «Перехват».",
        L"Closet Music", MB_YESNO | MB_ICONINFORMATION);
    if (answer != IDYES) return false;
    OpenCablePage();
    return true;
}

void SwitchMode(AppState& app, int mode) {
    if (mode == app.mode) return;
    if (mode == 1) {
        RefreshCableAvailability(app);
        if (!app.cable_available) {
            OfferCableInstall(app.hwnd);
            InvalidateRect(app.hwnd, nullptr, FALSE);
            return;
        }
    }
    const bool was_running = app.engine.running();
    if (was_running) app.engine.Stop();
    app.mode = mode;
    SaveSettings(app);
    if (was_running) StartEngine(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void StartEngine(AppState& app) {
    if (app.selected < 0 || app.selected >= static_cast<int>(app.sessions.size())) {
        MessageBoxW(app.hwnd, L"Включи музыку в плеере и нажми ↻.", L"Closet Music",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (app.mode == 1) {
        RefreshCableAvailability(app);
        if (!app.cable_available) {
            OfferCableInstall(app.hwnd);
            return;
        }
    }
    std::wstring error;
    const AudioSession& session = app.sessions[app.selected];
    const CaptureMode mode =
        app.mode == 1 ? CaptureMode::Cable : CaptureMode::Process;
    if (!app.engine.Start(session.pid, L"", app.preset, static_cast<float>(app.level),
                          mode, error)) {
        std::wstring message = L"Не удалось включить:\n\n" + error;
        MessageBoxW(app.hwnd, message.c_str(), L"Closet Music", MB_OK | MB_ICONERROR);
        return;
    }
    app.output_name = app.engine.output_name();
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void ToggleEngine(AppState& app) {
    if (app.engine.running()) {
        app.engine.Stop();
        InvalidateRect(app.hwnd, nullptr, FALSE);
    } else {
        StartEngine(app);
    }
}

void StartUpdate(AppState& app) {
    if (!app.update_ready || app.updating) return;
    std::wstring question = L"Скачать версию " + app.update_info.version +
                            L" и перезапустить приложение?";
    if (MessageBoxW(app.hwnd, question.c_str(), L"Closet Music",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) {
        return;
    }
    app.updating = true;
    InvalidateRect(app.hwnd, nullptr, FALSE);
    const UpdateInfo info = app.update_info;
    const HWND hwnd = app.hwnd;
    std::thread([hwnd, info] {
        wchar_t temp[MAX_PATH] = {};
        wchar_t file[MAX_PATH] = {};
        std::wstring error;
        if (!GetTempPathW(MAX_PATH, temp) ||
            !GetTempFileNameW(temp, L"cmu", 0, file)) {
            error = L"Не удалось создать временный файл";
            auto* payload = new std::wstring(error);
            if (!PostMessageW(hwnd, WM_APP_UPDATE_ERROR, 0,
                              reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
            return;
        }
        const std::wstring path = file;
        if (!DownloadUpdate(info, path, error)) {
            auto* payload = new std::wstring(error);
            if (!PostMessageW(hwnd, WM_APP_UPDATE_ERROR, 0,
                              reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
            return;
        }
        if (!ApplyUpdate(path, error)) {
            auto* payload = new std::wstring(error);
            if (!PostMessageW(hwnd, WM_APP_UPDATE_ERROR, 0,
                              reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
            return;
        }
        PostMessageW(hwnd, WM_APP_UPDATE_DONE, 0, 0);
    }).detach();
}

void BeginUpdateCheck(HWND hwnd, AppState& app) {
    if (app.checking || app.updating) return;
    app.checking = true;
    InvalidateRect(hwnd, nullptr, FALSE);
    std::thread([hwnd] {
        UpdateInfo info = CheckForUpdate(kAppVersion);
        if (info.available) {
            auto* copy = new UpdateInfo(info);
            if (!PostMessageW(hwnd, WM_APP_UPDATE_READY, 0,
                              reinterpret_cast<LPARAM>(copy))) {
                delete copy;
            }
        } else {
            PostMessageW(hwnd, WM_APP_UPDATE_NONE, 0, 0);
        }
    }).detach();
}

void Paint(AppState& app) {
    Gfx& g = app.gfx;
    if (!g.dc) return;
    Fill(g.dc, {0, 0, kWindowW, kWindowH}, g.bg);
    const Layout l = MakeLayout();
    DrawSidebar(app, l);
    DrawMain(app, l);
    DrawDropdown(app, l);
    DrawTitleBar(app);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    AppState* app = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (message) {
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(hwnd, &pt);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            if (pt.y < 34) {
                if (pt.x > rc.right - 44) return HTCLOSE;
                if (pt.x > rc.right - 82) return HTMINBUTTON;
                return HTCAPTION;
            }
            return HTCLIENT;
        }
        case WM_NCLBUTTONDOWN: {
            if (wparam == HTCLOSE) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
            if (wparam == HTMINBUTTON) {
                ShowWindow(hwnd, SW_MINIMIZE);
                return 0;
            }
            break;
        }
        case WM_CREATE: {
            auto* created = static_cast<AppState*>(
                reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            created->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
            LoadSettings(*created);
            created->output_name = DefaultOutputName();
            RefreshSources(*created);
            RefreshCableAvailability(*created);
            if (!created->gfx.Create(hwnd)) return -1;
            SetTimer(hwnd, TIMER_UI, 500, nullptr);
            SetTimer(hwnd, TIMER_UPDATE, 5 * 60 * 1000, nullptr);
            SetTimer(hwnd, TIMER_CLEANUP, 5000, nullptr);
            BeginUpdateCheck(hwnd, *created);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            if (app && app->gfx.dc) {
                Paint(*app);
                BitBlt(dc, 0, 0, kWindowW, kWindowH, app->gfx.dc, 0, 0, SRCCOPY);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (!app) break;
            const int x = GET_X_LPARAM(lparam);
            const int y = GET_Y_LPARAM(lparam);
            if (app->dragging) UpdateLevel(*app, x);
            const int hover = HitTest(*app, x, y);
            if (hover != app->hover) {
                app->hover = hover;
                SetCursor(LoadCursorW(nullptr, hover ? IDC_HAND : IDC_ARROW));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE: {
            if (app && app->hover) {
                app->hover = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!app) break;
            SetCapture(hwnd);
            const int x = GET_X_LPARAM(lparam);
            const int y = GET_Y_LPARAM(lparam);
            const int hit = HitTest(*app, x, y);
            if (app->dropdown) {
                if (hit >= 100 && hit < 100 + static_cast<int>(app->sessions.size())) {
                    app->selected = hit - 100;
                    app->dropdown = false;
                } else if (hit != 99) {
                    app->dropdown = false;
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (hit == 1) {
                ToggleEngine(*app);
            } else if (hit == 2) {
                RefreshSources(*app);
                app->dropdown = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (hit == 3) {
                RefreshSources(*app);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (hit >= 10 && hit < 15) {
                app->preset = kPresets[hit - 10].id;
                if (app->engine.running()) {
                    app->engine.Update(app->preset, static_cast<float>(app->level));
                }
                SaveSettings(*app);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (hit == 50 || hit == 51) {
                SwitchMode(*app, hit - 50);
            } else if (hit == 52) {
                OpenCablePage();
            } else if (hit == 30) {
                app->dragging = true;
                UpdateLevel(*app, x);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (hit == 40) {
                BeginUpdateCheck(hwnd, *app);
            } else if (hit == 20) {
                StartUpdate(*app);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (app) {
                if (app->dragging) SaveSettings(*app);
                app->dragging = false;
            }
            ReleaseCapture();
            return 0;
        }
        case WM_KEYDOWN: {
            if (!app) break;
            if (wparam == VK_SPACE) {
                ToggleEngine(*app);
            } else if (wparam == VK_ESCAPE && app->dropdown) {
                app->dropdown = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_TIMER: {
            if (app && wparam == TIMER_UI) {
                if (app->engine.running()) {
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                ++app->ui_tick;
                if (app->ui_tick % 10 == 0 && !app->engine.running() &&
                    RouteStateExists()) {
                    RecoverRoutedEndpoint();
                }
            } else if (app && wparam == TIMER_UPDATE) {
                BeginUpdateCheck(hwnd, *app);
            } else if (wparam == TIMER_CLEANUP) {
                KillTimer(hwnd, TIMER_CLEANUP);
                CleanupOldVersion();
            }
            return 0;
        }
        case WM_APP_UPDATE_READY: {
            std::unique_ptr<UpdateInfo> info(reinterpret_cast<UpdateInfo*>(lparam));
            if (app && info) {
                app->checking = false;
                if (!app->update_ready ||
                    IsNewerVersion(info->version, app->update_info.version)) {
                    app->update_info = *info;
                    app->update_ready = true;
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_APP_UPDATE_NONE: {
            if (app) {
                app->checking = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_APP_UPDATE_ERROR: {
            std::unique_ptr<std::wstring> error(reinterpret_cast<std::wstring*>(lparam));
            if (app && error) {
                std::wstring text = L"Не удалось обновить:\n\n" + *error;
                text += L"\n\nСкачать вручную: https://github.com/Cagema/closet-music/releases/latest";
                MessageBoxW(hwnd, text.c_str(), L"Closet Music", MB_OK | MB_ICONERROR);
                app->checking = false;
                app->updating = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_APP_UPDATE_DONE: {
            if (app) app->engine.Stop();
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_ENDSESSION:
        case WM_CLOSE: {
            if (app) {
                SaveSettings(*app);
                app->engine.Stop();
            }
            if (message == WM_CLOSE) DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            KillTimer(hwnd, TIMER_UI);
            KillTimer(hwnd, TIMER_UPDATE);
            KillTimer(hwnd, TIMER_CLEANUP);
            if (app) app->gfx.Destroy();
            PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int RunGui(HINSTANCE instance) {
    HANDLE instance_mutex =
        CreateMutexW(nullptr, TRUE, L"Local\\ClosetMusicSingleInstance");
    if (!instance_mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(instance_mutex);
        MessageBoxW(nullptr, L"Closet Music уже запущен.", L"Closet Music",
                    MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    RecoverDuckedVolume();
    RecoverRoutedEndpoint();

    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = WindowProc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (!cls.hIcon) cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    cls.hIconSm = cls.hIcon;
    cls.lpszClassName = kClassName;
    if (!RegisterClassExW(&cls)) {
        ReleaseMutex(instance_mutex);
        CloseHandle(instance_mutex);
        return 1;
    }

    auto* app = new AppState();
    const DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kClassName,
                                L"Closet Music — музыка из соседней комнаты", style,
                                CW_USEDEFAULT, CW_USEDEFAULT, kWindowW, kWindowH,
                                nullptr, nullptr, instance, app);
    if (!hwnd) {
        delete app;
        ReleaseMutex(instance_mutex);
        CloseHandle(instance_mutex);
        return 1;
    }

    MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    int corner = 2;
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    delete app;
    ReleaseMutex(instance_mutex);
    CloseHandle(instance_mutex);
    return static_cast<int>(message.wParam);
}

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR,
                    _In_ int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool watchdog = argc > 1 && wcscmp(argv[1], L"--watchdog") == 0;
    bool cli = argc > 1 && !watchdog;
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

    if (watchdog) {
        const int watchdog_result = RunWatchdog(argc, argv);
        CoUninitialize();
        if (argv) LocalFree(argv);
        return watchdog_result;
    }

    CleanupOldVersion();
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
