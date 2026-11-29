#include "audio.h"
#include "sessions.h"
#include "updater.h"

#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")

int RunCliPublic(int argc, wchar_t** argv);

namespace {

constexpr wchar_t kClassName[] = L"ClosetMusicNativeWindow";
constexpr UINT WM_APP_UPDATE_READY = WM_APP + 1;
constexpr UINT WM_APP_UPDATE_ERROR = WM_APP + 3;
constexpr UINT WM_APP_UPDATE_DONE = WM_APP + 4;
constexpr UINT_PTR TIMER_UI = 1;

constexpr float kWindowW = 1040.0f;
constexpr float kWindowH = 680.0f;
constexpr float kPad = 24.0f;
constexpr float kSideW = 240.0f;
constexpr float kGap = 20.0f;
constexpr float kRightX = kPad + kSideW + kGap;

D2D1_COLOR_F C(UINT32 rgb, float alpha = 1.0f) {
    return D2D1::ColorF(rgb, alpha);
}

const D2D1_COLOR_F kBg = C(0x0E1013);
const D2D1_COLOR_F kInk = C(0xF2EADF);
const D2D1_COLOR_F kMuted = C(0xA79F93);
const D2D1_COLOR_F kDim = C(0x6F6A62);
const D2D1_COLOR_F kPanel = C(0x15181C);
const D2D1_COLOR_F kPanel2 = C(0x1B1F24);
const D2D1_COLOR_F kLine = C(0xF2EADF, 0.10f);
const D2D1_COLOR_F kAmber = C(0xD9A066);
const D2D1_COLOR_F kSage = C(0x7F9B92);
const D2D1_COLOR_F kRose = C(0xB97872);

struct AppState;

struct Gfx {
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> brand;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> display;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> body;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> bodyBold;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> smallText;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> smallRight;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tiny;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> label;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> button;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> chip;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> iconText;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> mono;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> monoSmall;
};

struct AppState {
    HWND hwnd = nullptr;
    NativeEngine engine;
    Gfx gfx;
    std::vector<AudioSession> sessions;
    int selected = -1;
    int preset = 3;
    int level = 6;
    bool dropdown = false;
    bool dragging = false;
    bool updating = false;
    bool update_ready = false;
    UpdateInfo update_info;
    int hover = 0;
    float phase = 0.0f;
    std::wstring output_name;
    int frame = 0;
};

struct Layout {
    D2D1_RECT_F source;
    D2D1_RECT_F refresh;
    D2D1_RECT_F presets[5];
    D2D1_RECT_F slider;
    D2D1_RECT_F play;
    D2D1_RECT_F update;
    D2D1_RECT_F wall;
};

Layout MakeLayout(float width, float height) {
    Layout r{};
    r.source = D2D1::RectF(kPad, 64, kPad + kSideW, 136);
    r.refresh = D2D1::RectF(kPad + kSideW - 30, 72, kPad + kSideW - 10, 92);
    for (int i = 0; i < 5; ++i) {
        const float y = 178.0f + i * 39.0f;
        r.presets[i] = D2D1::RectF(kPad, y, kPad + kSideW, y + 34);
    }
    r.slider = D2D1::RectF(kPad, 424, kPad + kSideW, 450);
    r.play = D2D1::RectF(kRightX, 506, kRightX + 168, 550);
    r.update = D2D1::RectF(width - 220, height - 52, width - kPad, height - 20);
    r.wall = D2D1::RectF(kRightX, 58, width - kPad, 488);
    return r;
}

bool InRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

void SetColor(ID2D1SolidColorBrush* brush, const D2D1_COLOR_F& color) {
    brush->SetColor(color);
}

void FillRounded(Gfx& g, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color) {
    SetColor(g.brush.Get(), color);
    g.rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), g.brush.Get());
}

void StrokeRounded(Gfx& g, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color,
                   float width = 1.0f) {
    SetColor(g.brush.Get(), color);
    g.rt->DrawRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), g.brush.Get(), width);
}

void Text(Gfx& g, const std::wstring& text,
          const Microsoft::WRL::ComPtr<IDWriteTextFormat>& format,
          const D2D1_RECT_F& rect, const D2D1_COLOR_F& color,
          D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_CLIP) {
    SetColor(g.brush.Get(), color);
    g.rt->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format.Get(), rect,
                   g.brush.Get(), options, DWRITE_MEASURING_MODE_NATURAL);
}

void CreateFormat(Gfx& g, const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight,
                  DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT paragraph,
                  Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
    g.dwrite->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                               DWRITE_FONT_STRETCH_NORMAL, size, L"ru-ru", &out);
    out->SetTextAlignment(align);
    out->SetParagraphAlignment(paragraph);
    out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

bool CreateGraphics(Gfx& g) {
    if (g.factory) return true;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g.factory.GetAddressOf())))
        return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(g.dwrite.GetAddressOf())))) {
        return false;
    }

    CreateFormat(g, L"Segoe UI", 11, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.brand);
    CreateFormat(g, L"Segoe UI", 31, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.display);
    g.display->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 34.0f, 28.0f);
    CreateFormat(g, L"Segoe UI", 11, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.body);
    CreateFormat(g, L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.bodyBold);
    CreateFormat(g, L"Segoe UI", 9, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.smallText);
    CreateFormat(g, L"Segoe UI", 9, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.smallRight);
    CreateFormat(g, L"Segoe UI", 8.5f, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.tiny);
    CreateFormat(g, L"Segoe UI", 8.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.label);
    CreateFormat(g, L"Segoe UI", 11, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, g.button);
    CreateFormat(g, L"Segoe UI", 9, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, g.chip);
    CreateFormat(g, L"Segoe UI", 16, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, g.iconText);
    CreateFormat(g, L"Consolas", 14, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.mono);
    CreateFormat(g, L"Consolas", 9, DWRITE_FONT_WEIGHT_NORMAL,
                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, g.monoSmall);
    return true;
}

bool CreateRenderTarget(AppState& app) {
    if (!CreateGraphics(app.gfx)) return false;
    RECT rc{};
    GetClientRect(app.hwnd, &rc);
    const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom));
    const D2D1_HWND_RENDER_TARGET_PROPERTIES props =
        D2D1::HwndRenderTargetProperties(app.hwnd, size);
    const D2D1_RENDER_TARGET_PROPERTIES rt_props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
    if (FAILED(app.gfx.factory->CreateHwndRenderTarget(rt_props, props, &app.gfx.rt))) {
        return false;
    }
    app.gfx.rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return SUCCEEDED(app.gfx.rt->CreateSolidColorBrush(C(0xFFFFFF), &app.gfx.brush));
}

struct PresetInfo {
    int id;
    const wchar_t* title;
    const wchar_t* subtitle;
};

const PresetInfo kPresets[] = {
    {3, L"Сосед за стеной", L"максимальная изоляция"},
    {1, L"Кухня", L"ближе к залу"},
    {2, L"Коридор", L"дверь приоткрыта"},
    {0, L"Туалет", L"кафель, дверь закрыта"},
    {4, L"Клуб", L"кафель и жесть"},
};

int PresetRow(int id) {
    for (int i = 0; i < 5; ++i) {
        if (kPresets[i].id == id) return i;
    }
    return 0;
}

void DrawPresetGlyph(Gfx& g, const D2D1_RECT_F& r, int id, const D2D1_COLOR_F& color) {
    StrokeRounded(g, r, 4, color, 1.0f);
    SetColor(g.brush.Get(), color);
    const float x = r.left;
    const float y = r.top;
    switch (id) {
        case 0:
            for (int i = 1; i <= 3; ++i) {
                const float tx = x + i * 4.0f;
                g.rt->DrawLine(D2D1::Point2F(tx, y + 4), D2D1::Point2F(tx, y + 14),
                               g.brush.Get(), 1.0f);
            }
            break;
        case 1:
            g.rt->DrawLine(D2D1::Point2F(x + 4, y + 7), D2D1::Point2F(x + 14, y + 7),
                           g.brush.Get(), 1.0f);
            g.rt->DrawLine(D2D1::Point2F(x + 4, y + 12), D2D1::Point2F(x + 12, y + 12),
                           g.brush.Get(), 1.0f);
            break;
        case 2:
            g.rt->DrawLine(D2D1::Point2F(x + 4, y + 14), D2D1::Point2F(x + 14, y + 4),
                           g.brush.Get(), 1.0f);
            break;
        case 3:
            g.rt->FillRectangle(D2D1::RectF(x + 7, y + 3, x + 11, y + 15), g.brush.Get());
            break;
        default:
            for (int yy = 5; yy <= 13; yy += 4) {
                for (int xx = 5; xx <= 13; xx += 4) {
                    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + xx, y + yy), 1.1f, 1.1f),
                                      g.brush.Get());
                }
            }
            break;
    }
}

void DrawGlows(AppState& app) {
    Gfx& g = app.gfx;
    SetColor(g.brush.Get(), C(0xD9A066, 0.055f));
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(860, 20), 330, 250), g.brush.Get());
    SetColor(g.brush.Get(), C(0x7F9B92, 0.045f));
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(30, 660), 360, 280), g.brush.Get());
}

void DrawSource(AppState& app, const Layout& l) {
    Gfx& g = app.gfx;
    FillRounded(g, l.source, 11, kPanel);
    StrokeRounded(g, l.source, 11,
                  app.hover == 2 ? C(0xD9A066, 0.55f) : kLine, 1.0f);

    const D2D1_RECT_F icon = D2D1::RectF(l.source.left + 12, l.source.top + 12,
                                         l.source.left + 52, l.source.top + 52);
    FillRounded(g, icon, 9, C(0xD9A066));
    SetColor(g.brush.Get(), C(0xC96F5F, 0.65f));
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(icon.right - 4, icon.top + 7), 22, 22),
                      g.brush.Get());
    SetColor(g.brush.Get(), C(0x6B7F9E, 0.45f));
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(icon.left + 5, icon.bottom - 4), 20, 20),
                      g.brush.Get());
    std::wstring letter = L"?";
    if (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size())) {
        const std::wstring& name = app.sessions[app.selected].name;
        if (!name.empty()) letter = std::wstring(1, static_cast<wchar_t>(towupper(name[0])));
    }
    Text(g, letter, g.iconText,
         D2D1::RectF(icon.left, icon.top, icon.right, icon.bottom), C(0x171512));

    Text(g, L"ИСТОЧНИК", g.label,
         D2D1::RectF(l.source.left + 64, l.source.top + 9, l.source.right - 10,
                     l.source.top + 22),
         kDim);
    std::wstring name = L"Нет источника";
    if (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size())) {
        name = app.sessions[app.selected].name;
    }
    Text(g, name, g.bodyBold,
         D2D1::RectF(l.source.left + 64, l.source.top + 23, l.source.right - 12,
                     l.source.top + 40),
         kInk);

    const float base = l.source.top + 48;
    const float peak = (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size()))
                           ? app.sessions[app.selected].peak
                           : 0.0f;
    for (int i = 0; i < 6; ++i) {
        float h = 3.0f + 6.0f * (0.35f + 0.65f * peak);
        if (app.engine.running()) {
            h = 4.0f + 7.0f * (0.5f + 0.5f * std::sin(app.phase * 1.7f + i * 0.8f));
        }
        const float x = l.source.left + 64 + i * 6.0f;
        SetColor(g.brush.Get(), kSage);
        g.rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, base - h, x + 3, base), 1.5f, 1.5f),
            g.brush.Get());
    }

    FillRounded(g, l.refresh, 10,
                app.hover == 3 ? C(0xF2EADF, 0.10f) : C(0xF2EADF, 0.04f));
    Text(g, L"↻", g.button,
         D2D1::RectF(l.refresh.left, l.refresh.top - 1, l.refresh.right, l.refresh.bottom),
         app.hover == 3 ? kInk : kMuted);
}

void DrawSidebar(AppState& app, const Layout& l) {
    Gfx& g = app.gfx;
    DrawSource(app, l);

    Text(g, L"КОМНАТА", g.label, D2D1::RectF(kPad, 155, kPad + kSideW, 170), kDim);
    for (int i = 0; i < 5; ++i) {
        const PresetInfo& p = kPresets[i];
        const bool active = app.preset == p.id;
        const bool hovered = app.hover == 10 + i;
        const D2D1_COLOR_F fill = active ? C(0xD9A066, 0.10f)
                                         : (hovered ? C(0xF2EADF, 0.055f) : kPanel);
        FillRounded(g, l.presets[i], 8, fill);
        StrokeRounded(g, l.presets[i], 8,
                      active ? C(0xD9A066, 0.30f) : (hovered ? C(0xF2EADF, 0.18f) : kLine),
                      1.0f);
        const D2D1_RECT_F glyph = D2D1::RectF(l.presets[i].left + 10,
                                             l.presets[i].top + 8,
                                             l.presets[i].left + 28,
                                             l.presets[i].top + 26);
        DrawPresetGlyph(g, glyph, p.id, active ? kAmber : kMuted);
        Text(g, p.title, g.body,
             D2D1::RectF(l.presets[i].left + 38, l.presets[i].top + 5,
                         l.presets[i].right - 18, l.presets[i].top + 20),
             active ? kInk : kMuted);
        Text(g, p.subtitle, g.tiny,
             D2D1::RectF(l.presets[i].left + 38, l.presets[i].top + 19,
                         l.presets[i].right - 10, l.presets[i].top + 32),
             kDim);
        if (active) {
            SetColor(g.brush.Get(), kAmber);
            g.rt->FillEllipse(D2D1::Ellipse(
                                  D2D1::Point2F(l.presets[i].right - 12, l.presets[i].top + 17),
                                  2.5f, 2.5f),
                              g.brush.Get());
        }
    }

    Text(g, L"ТИШЕ НА", g.label, D2D1::RectF(kPad, 394, kPad + 120, 410), kDim);
    wchar_t level[32];
    swprintf_s(level, L"%d дБ", app.level);
    Text(g, level, g.smallRight,
         D2D1::RectF(kPad + kSideW - 100, 392, kPad + kSideW, 410), kInk);

    const float track_y = 431.0f;
    SetColor(g.brush.Get(), C(0xF2EADF, 0.12f));
    g.rt->DrawLine(D2D1::Point2F(kPad, track_y), D2D1::Point2F(kPad + kSideW, track_y),
                   g.brush.Get(), 3.0f);
    const float t = static_cast<float>(app.level) / 18.0f;
    const float knob_x = kPad + t * kSideW;
    SetColor(g.brush.Get(), kAmber);
    g.rt->DrawLine(D2D1::Point2F(kPad, track_y), D2D1::Point2F(knob_x, track_y),
                   g.brush.Get(), 3.0f);
    g.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, track_y), 6.0f, 6.0f),
                      g.brush.Get());

    Text(g, L"0.5% оригинала · DSP", g.tiny,
         D2D1::RectF(kPad, 468, kPad + kSideW, 486), kDim);
    std::wstring version = L"v";
    version += kAppVersion;
    Text(g, version, g.tiny, D2D1::RectF(kPad, 650, kPad + 100, 668), kDim);
}

void DrawWall(AppState& app, const Layout& l) {
    Gfx& g = app.gfx;
    FillRounded(g, l.wall, 14, C(0x171A1F));
    g.rt->PushAxisAlignedClip(l.wall, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    SetColor(g.brush.Get(), C(0xD9A066, 0.14f));
    g.rt->FillEllipse(
        D2D1::Ellipse(D2D1::Point2F(l.wall.right - 130, l.wall.top + 70), 260, 210),
        g.brush.Get());
    SetColor(g.brush.Get(), C(0x7F9B92, 0.10f));
    g.rt->FillEllipse(
        D2D1::Ellipse(D2D1::Point2F(l.wall.left + 80, l.wall.bottom - 30), 240, 170),
        g.brush.Get());
    SetColor(g.brush.Get(), C(0xF2EADF, 0.055f));
    for (int i = 0; i < 3; ++i) {
        g.rt->DrawEllipse(
            D2D1::Ellipse(D2D1::Point2F(l.wall.right - 160, l.wall.top + 40),
                          70.0f + i * 34.0f, 70.0f + i * 34.0f),
            g.brush.Get(), 1.0f);
    }
    g.rt->PopAxisAlignedClip();
    StrokeRounded(g, l.wall, 14, C(0xF2EADF, 0.12f), 1.0f);

    Text(g, L"ЗА СТЕНОЙ", g.label,
         D2D1::RectF(l.wall.left + 26, l.wall.top + 22, l.wall.right - 26,
                     l.wall.top + 38),
         kAmber);
    Text(g, L"Слышно только то,\nчто прошло\nсквозь стену.", g.display,
         D2D1::RectF(l.wall.left + 26, l.wall.top + 46, l.wall.left + 470,
                     l.wall.top + 176),
         kInk);

    const float chip_y = l.wall.top + 188;
    const struct {
        const wchar_t* text;
        float width;
    } chips[] = {{L"0.5% оригинала", 112}, {L"−46 дБ", 64}, {L"без кабеля", 88}};
    float chip_x = l.wall.left + 26;
    for (int i = 0; i < 3; ++i) {
        const D2D1_RECT_F r = D2D1::RectF(chip_x, chip_y, chip_x + chips[i].width, chip_y + 23);
        FillRounded(g, r, 12, i == 0 ? C(0xD9A066, 0.10f) : C(0xF2EADF, 0.03f));
        StrokeRounded(g, r, 12, i == 0 ? C(0xD9A066, 0.35f) : C(0xF2EADF, 0.15f), 1.0f);
        Text(g, chips[i].text, g.chip,
             D2D1::RectF(r.left, r.top - 1, r.right, r.bottom), i == 0 ? kAmber : kMuted);
        chip_x += chips[i].width + 6;
    }

    const float base = l.wall.bottom - 28;
    const float max_h = 54.0f;
    const float start = l.wall.left + 26;
    const float width = l.wall.right - l.wall.left - 52;
    const int bars = 44;
    const float step = width / bars;
    const float energy = app.engine.running()
                             ? std::clamp((app.engine.source_lufs() + 60.0f) / 40.0f, 0.12f, 1.0f)
                             : 0.12f;
    for (int i = 0; i < bars; ++i) {
        float h = 3.0f;
        if (app.engine.running()) {
            const float envelope = 0.45f + 0.55f * std::sin(i * 0.73f + 1.2f);
            const float wave = 0.5f + 0.5f * std::sin(app.phase * 2.2f + i * 0.55f);
            h = 5.0f + max_h * energy * envelope * wave;
        }
        const float x = start + i * step;
        SetColor(g.brush.Get(), C(0xD9A066, app.engine.running() ? 0.82f : 0.28f));
        g.rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, base - h, x + 3, base), 1.5f, 1.5f),
            g.brush.Get());
    }
}

void DrawMain(AppState& app, const Layout& l) {
    Gfx& g = app.gfx;
    Text(g, L"СЕЙЧАС ИГРАЕТ", g.label,
         D2D1::RectF(kRightX, 42, kRightX + 200, 56), kDim);
    if (app.engine.running()) {
        Text(g, L"● LIVE", g.smallRight,
             D2D1::RectF(l.wall.right - 120, 42, l.wall.right, 56), kSage);
    }
    DrawWall(app, l);

    const bool play_hover = app.hover == 1;
    FillRounded(g, l.play, 10, play_hover ? kAmber : kInk);
    Text(g, app.engine.running() ? L"■ Выключить" : L"▶ Включить", g.button,
         D2D1::RectF(l.play.left, l.play.top, l.play.right, l.play.bottom),
         C(0x171512));

    const float lufs_x = l.play.right + 24;
    const float lufs = app.engine.running() ? app.engine.source_lufs() : -70.0f;
    wchar_t value[32];
    if (lufs > -60.0f) {
        swprintf_s(value, L"%.1f", static_cast<double>(lufs));
        for (wchar_t* p = value; *p; ++p) {
            if (*p == L'-') *p = L'−';
        }
    } else {
        wcscpy_s(value, L"—");
    }
    Text(g, value, g.mono, D2D1::RectF(lufs_x, 508, lufs_x + 90, 530), kInk);
    Text(g, L"LUFS источника", g.tiny,
         D2D1::RectF(lufs_x, 530, lufs_x + 120, 545), kDim);

    const std::wstring out = app.output_name.empty() ? L"Динамики" : app.output_name;
    Text(g, out, g.smallRight,
         D2D1::RectF(l.wall.right - 280, 508, l.wall.right, 524), kMuted);
    wchar_t rate[32];
    swprintf_s(rate, L"%d кГц", app.engine.running() ? app.engine.sample_rate() : 48000);
    Text(g, rate, g.smallRight,
         D2D1::RectF(l.wall.right - 280, 524, l.wall.right, 540), kDim);

    if (app.update_ready || app.updating) {
        const bool hover = app.hover == 20;
        FillRounded(g, l.update, 8, hover ? C(0xD9A066, 0.14f) : C(0xF2EADF, 0.03f));
        StrokeRounded(g, l.update, 8, C(0xD9A066, 0.35f), 1.0f);
        std::wstring label = app.updating
                                 ? L"Загрузка…"
                                 : (L"Обновить до " + app.update_info.version);
        Text(g, label, g.button,
             D2D1::RectF(l.update.left, l.update.top - 1, l.update.right, l.update.bottom),
             kAmber);
    }
}

void DrawDropdown(AppState& app, const Layout& l) {
    Gfx& g = app.gfx;
    if (!app.dropdown) return;
    const int count = std::min<int>(static_cast<int>(app.sessions.size()), 7);
    const float top = l.source.bottom + 4;
    const float height = 8.0f + (count > 0 ? count : 1) * 34.0f;
    const D2D1_RECT_F panel = D2D1::RectF(l.source.left, top, l.source.right, top + height);
    FillRounded(g, panel, 10, C(0x14171B));
    StrokeRounded(g, panel, 10, kLine, 1.0f);

    if (count == 0) {
        Text(g, L"Нет активных сессий", g.smallText,
             D2D1::RectF(panel.left + 12, panel.top + 8, panel.right - 12, panel.bottom - 8),
             kDim);
        return;
    }
    for (int i = 0; i < count; ++i) {
        const D2D1_RECT_F row = D2D1::RectF(panel.left + 4, panel.top + 4 + i * 34,
                                            panel.right - 4, panel.top + 4 + i * 34 + 32);
        if (i == app.selected || app.hover == 100 + i) {
            FillRounded(g, row, 7, C(0xD9A066, i == app.selected ? 0.12f : 0.07f));
        }
        std::wstring name = app.sessions[i].name;
        if (app.sessions[i].peak > 0.001f) name = L"▶ " + name;
        Text(g, name, g.smallText,
             D2D1::RectF(row.left + 8, row.top + 3, row.right - 8, row.top + 18),
             i == app.selected ? kInk : kMuted);
        wchar_t pid[32];
        swprintf_s(pid, L"pid %lu", app.sessions[i].pid);
        Text(g, pid, g.monoSmall,
             D2D1::RectF(row.left + 8, row.top + 17, row.right - 8, row.top + 31), kDim);
    }
}

int HitTest(AppState& app, float x, float y) {
    const Layout l = MakeLayout(kWindowW, kWindowH);
    if (app.dropdown) {
        const float top = l.source.bottom + 4;
        const int count = std::min<int>(static_cast<int>(app.sessions.size()), 7);
        for (int i = 0; i < count; ++i) {
            const D2D1_RECT_F row = D2D1::RectF(l.source.left + 4, top + 4 + i * 34,
                                                l.source.right - 4, top + 4 + i * 34 + 32);
            if (InRect(x, y, row)) return 100 + i;
        }
        if (InRect(x, y, D2D1::RectF(l.source.left, top, l.source.right,
                                     top + 8 + (count ? count : 1) * 34))) {
            return 99;
        }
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
    if (InRect(x, y, l.slider)) return 30;
    return 0;
}

void RefreshSources(AppState& app) {
    const DWORD previous = (app.selected >= 0 && app.selected < static_cast<int>(app.sessions.size()))
                               ? app.sessions[app.selected].pid
                               : 0;
    app.sessions = ListAudioSessions();
    app.selected = app.sessions.empty() ? -1 : 0;
    for (int i = 0; i < static_cast<int>(app.sessions.size()); ++i) {
        if (app.sessions[i].pid == previous) {
            app.selected = i;
            break;
        }
    }
}

void UpdateLevel(AppState& app, float x) {
    const float t = std::clamp((x - kPad) / kSideW, 0.0f, 1.0f);
    app.level = static_cast<int>(std::lround(t * 18.0f));
    if (app.engine.running()) app.engine.Update(app.preset, static_cast<float>(app.level));
}

void StartEngine(AppState& app) {
    if (app.selected < 0 || app.selected >= static_cast<int>(app.sessions.size())) {
        MessageBoxW(app.hwnd, L"Включи музыку в плеере и нажми ↻.", L"Closet Music",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring error;
    const AudioSession& session = app.sessions[app.selected];
    if (!app.engine.Start(session.pid, L"", app.preset, static_cast<float>(app.level), error)) {
        std::wstring message = L"Не удалось включить:\n\n" + error;
        MessageBoxW(app.hwnd, message.c_str(), L"Closet Music", MB_OK | MB_ICONERROR);
        return;
    }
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

void DrawTitleBar(AppState& app) {
    Gfx& g = app.gfx;
    const float w = kWindowW;
    SetColor(g.brush.Get(), C(0x0B0D10));
    g.rt->FillRectangle(D2D1::RectF(0, 0, w, 34), g.brush.Get());
    SetColor(g.brush.Get(), kLine);
    g.rt->DrawLine(D2D1::Point2F(0, 34), D2D1::Point2F(w, 34), g.brush.Get(), 1.0f);

    Text(g, L"CLOSET MUSIC", g.brand, D2D1::RectF(20, 8, 180, 26), kInk);
    Text(g, L"музыка из соседней комнаты", g.tiny,
         D2D1::RectF(150, 11, 420, 26), kDim);

    // minimize
    SetColor(g.brush.Get(), kMuted);
    g.rt->DrawLine(D2D1::Point2F(w - 76, 17), D2D1::Point2F(w - 60, 17), g.brush.Get(), 1.0f);
    // close
    g.rt->DrawLine(D2D1::Point2F(w - 39, 12), D2D1::Point2F(w - 29, 22), g.brush.Get(), 1.0f);
    g.rt->DrawLine(D2D1::Point2F(w - 29, 12), D2D1::Point2F(w - 39, 22), g.brush.Get(), 1.0f);
}

void Paint(AppState& app) {
    Gfx& g = app.gfx;
    g.rt->BeginDraw();
    g.rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g.rt->Clear(kBg);
    DrawGlows(app);
    const Layout l = MakeLayout(kWindowW, kWindowH);
    DrawSidebar(app, l);
    DrawMain(app, l);
    DrawDropdown(app, l);
    DrawTitleBar(app);
    const HRESULT hr = g.rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        g.rt.Reset();
        g.brush.Reset();
        InvalidateRect(app.hwnd, nullptr, FALSE);
    }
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
            created->output_name = DefaultOutputName();
            RefreshSources(*created);
            SetTimer(hwnd, TIMER_UI, 50, nullptr);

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
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            if (app) {
                if (!app->gfx.rt && !CreateRenderTarget(*app)) {
                    EndPaint(hwnd, &ps);
                    return 0;
                }
                Paint(*app);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (!app) break;
            const float x = static_cast<float>(GET_X_LPARAM(lparam));
            const float y = static_cast<float>(GET_Y_LPARAM(lparam));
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
            const float x = static_cast<float>(GET_X_LPARAM(lparam));
            const float y = static_cast<float>(GET_Y_LPARAM(lparam));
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
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (hit == 30) {
                app->dragging = true;
                UpdateLevel(*app, x);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (hit == 20) {
                StartUpdate(*app);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (app) app->dragging = false;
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
            if (app && wparam == TIMER_UI && app->engine.running()) {
                app->phase += 0.28f;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_APP_UPDATE_READY: {
            std::unique_ptr<UpdateInfo> info(reinterpret_cast<UpdateInfo*>(lparam));
            if (app && info) {
                app->update_info = *info;
                app->update_ready = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_APP_UPDATE_ERROR: {
            std::unique_ptr<std::wstring> error(reinterpret_cast<std::wstring*>(lparam));
            if (app && error) {
                std::wstring text = L"Не удалось обновить:\n\n" + *error;
                MessageBoxW(hwnd, text.c_str(), L"Closet Music", MB_OK | MB_ICONERROR);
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
            KillTimer(hwnd, TIMER_UI);
            PostQuitMessage(0);
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int RunGui(HINSTANCE instance) {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = WindowProc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (!cls.hIcon) cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    cls.hIconSm = cls.hIcon;
    cls.lpszClassName = kClassName;
    if (!RegisterClassExW(&cls)) return 1;

    auto* app = new AppState();
    const DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, kClassName,
                                L"Closet Music — музыка из соседней комнаты", style,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                static_cast<int>(kWindowW), static_cast<int>(kWindowH),
                                nullptr, nullptr, instance, app);
    if (!hwnd) {
        delete app;
        return 1;
    }

    MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    int corner = 2;
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    const COLORREF caption = RGB(14, 16, 19);
    const COLORREF caption_text = RGB(242, 234, 223);
    const COLORREF border_color = RGB(36, 40, 46);
    DwmSetWindowAttribute(hwnd, 35, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, 36, &caption_text, sizeof(caption_text));
    DwmSetWindowAttribute(hwnd, 34, &border_color, sizeof(border_color));
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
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
