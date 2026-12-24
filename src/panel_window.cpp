// SPDX-License-Identifier: GPL-3.0-or-later
#include "panel_window.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Gdiplus { // its headers count on the macros
using std::max;
using std::min;
} // namespace Gdiplus
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4458)
#endif
#include <gdiplus.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace top2000 {
namespace {

constexpr wchar_t kClass[] = L"vise_top2000_panel";
constexpr DWORD kStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
constexpr float kEm = 0.85f; // VISE's sizes are of a whole line, GDI+'s of the letters

Gdiplus::Color color(float r, float g, float b, float a)
{
    const auto byte = [](float v) { return static_cast<BYTE>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return {byte(a), byte(r), byte(g), byte(b)};
}

std::wstring wide(vise_str_view_t text)
{
    const int bytes = static_cast<int>(text.len);
    std::wstring out(static_cast<std::size_t>(std::max(0, ::MultiByteToWideChar(CP_UTF8, 0, text.data, bytes, nullptr, 0))), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data, bytes, out.data(), static_cast<int>(out.size()));
    return out;
}

// VISE's drawing calls, as far as draw_panel uses them, on a GDI+ picture.
// Without `paint` they only find out how much room the panel takes.
struct Canvas {
    Gdiplus::Graphics& to;
    bool paint = false;
    Gdiplus::Bitmap* cover = nullptr;
    Gdiplus::StringFormat format{Gdiplus::StringFormat::GenericTypographic()};
    float x0 = 1e9f, y0 = 1e9f, x1 = 0.0f, y1 = 0.0f;

    static Canvas& of(void* ctx) { return *static_cast<Canvas*>(ctx); }

    static Gdiplus::Font font(float size, int weight)
    {
        const wchar_t* const name = weight == VISE_TEXT_WEIGHT_SEMIBOLD ? L"Segoe UI Semibold" : L"Segoe UI";
        const int style = weight == VISE_TEXT_WEIGHT_BOLD ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular;
        const Gdiplus::FontFamily family(name);
        if (family.IsAvailable())
            return {&family, size * kEm, style, Gdiplus::UnitPixel};
        return {Gdiplus::FontFamily::GenericSansSerif(), size * kEm, style, Gdiplus::UnitPixel};
    }
    Gdiplus::RectF measure(const std::wstring& text, float size, int weight) const
    {
        Gdiplus::RectF box;
        const auto f = font(size, weight);
        to.MeasureString(text.c_str(), static_cast<INT>(text.size()), &f, Gdiplus::PointF(0.0f, 0.0f), &format, &box);
        return box;
    }

    static void VISE_CALL rect(void* ctx, float x, float y, float w, float h, float r, float g, float b, float a, float)
    {
        Canvas& c = of(ctx);
        c.x0 = std::min(c.x0, x);
        c.y0 = std::min(c.y0, y);
        c.x1 = std::max(c.x1, x + w);
        c.y1 = std::max(c.y1, y + h);
        if (c.paint) {
            const Gdiplus::SolidBrush brush(color(r, g, b, a));
            c.to.FillRectangle(&brush, x, y, w, h);
        }
    }
    static void VISE_CALL line(void* ctx, float ax, float ay, float bx, float by, float r, float g, float b, float a, float thick)
    {
        if (Canvas& c = of(ctx); c.paint) {
            const Gdiplus::Pen pen(color(r, g, b, a), thick);
            c.to.DrawLine(&pen, ax, ay, bx, by);
        }
    }
    static void VISE_CALL text(void* ctx, float x, float y, vise_str_view_t t, float size, int32_t weight, float r, float g,
                               float b, float a, int32_t align)
    {
        Canvas& c = of(ctx);
        if (!c.paint || t.len == 0u)
            return;
        const std::wstring s = wide(t);
        const auto f = font(size, weight);
        if (align == VISE_TEXT_ALIGN_RIGHT)
            x -= c.measure(s, size, weight).Width;
        const Gdiplus::SolidBrush brush(color(r, g, b, a));
        c.to.DrawString(s.c_str(), static_cast<INT>(s.size()), &f, Gdiplus::PointF(x, y), &c.format, &brush);
    }
    static void VISE_CALL text_size(void* ctx, vise_str_view_t t, float size, int32_t weight, float* w, float* h)
    {
        const auto box = t.len == 0u ? Gdiplus::RectF{} : of(ctx).measure(wide(t), size, weight);
        *w = box.Width;
        *h = box.Height;
    }
    static int32_t VISE_CALL picture(void* ctx, uint32_t, float x, float y, float w, float h, float, float, float, float)
    {
        if (Canvas& c = of(ctx); c.paint && c.cover)
            c.to.DrawImage(c.cover, x, y, w, h);
        return 1;
    }

    vise_draw_api_v1 api(float width, float height)
    {
        vise_draw_api_v1 d{};
        d.size = sizeof(d);
        d.ctx = this;
        d.viewport_width = width;
        d.viewport_height = height;
        d.draw_rect = &rect;
        d.draw_line = &line;
        d.draw_text_px = &text;
        d.measure_text_px = &text_size;
        d.draw_canvas = &picture;
        return d;
    }
};

// Pixels Windows can put on the screen, with the alpha multiplied in.
class Picture {
public:
    Picture(int w, int h) : size{w, h}
    {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h; // the top row first
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc = ::CreateCompatibleDC(nullptr);
        bitmap_ = ::CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0u);
        before_ = bitmap_ ? ::SelectObject(dc, bitmap_) : nullptr;
    }
    ~Picture()
    {
        if (before_)
            ::SelectObject(dc, before_);
        if (bitmap_)
            ::DeleteObject(bitmap_);
        ::DeleteDC(dc);
    }
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;

    HDC dc = nullptr;
    void* bits = nullptr;
    SIZE size{};

private:
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ before_ = nullptr;
};

void prepare(Gdiplus::Graphics& to)
{
    to.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    to.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    to.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    to.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
}

// The panel as a picture, and where it goes in a game picture of `game` pixels.
std::unique_ptr<Picture> paint(const Panel& panel, bool right, SIZE game, POINT& at)
{
    std::vector<std::uint8_t> pixels = panel.details.cover; // RGBA; GDI+ takes BGRA
    std::unique_ptr<Gdiplus::Bitmap> cover;
    if (pixels.size() == std::size_t{kCoverSize} * kCoverSize * 4u) {
        for (std::size_t i = 0; i < pixels.size(); i += 4u)
            std::swap(pixels[i], pixels[i + 2u]);
        cover = std::make_unique<Gdiplus::Bitmap>(static_cast<INT>(kCoverSize), static_cast<INT>(kCoverSize),
                                                  static_cast<INT>(kCoverSize * 4u), PixelFormat32bppARGB, pixels.data());
    }
    const auto draw = [&](Gdiplus::Graphics& to, bool for_real) {
        prepare(to);
        Canvas canvas{to, for_real, cover.get()};
        const auto api = canvas.api(static_cast<float>(game.cx), static_cast<float>(game.cy));
        (void)draw_panel(api, panel, cover ? 1u : 0u, right, 1.0f);
        return RECT{static_cast<LONG>(std::floor(canvas.x0)), static_cast<LONG>(std::floor(canvas.y0)),
                    static_cast<LONG>(std::ceil(canvas.x1)), static_cast<LONG>(std::ceil(canvas.y1))};
    };
    Gdiplus::Bitmap nowhere(1, 1, PixelFormat32bppPARGB);
    Gdiplus::Graphics measuring(&nowhere);
    const RECT room = draw(measuring, false);
    if (room.right <= room.left || room.bottom <= room.top)
        return nullptr;
    auto out = std::make_unique<Picture>(room.right - room.left, room.bottom - room.top);
    if (!out->bits)
        return nullptr;
    Gdiplus::Bitmap target(out->size.cx, out->size.cy, out->size.cx * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(out->bits));
    Gdiplus::Graphics to(&target);
    to.TranslateTransform(static_cast<float>(-room.left), static_cast<float>(-room.top));
    (void)draw(to, true);
    to.Flush(Gdiplus::FlushIntentionSync);
    at = {room.left, room.top};
    return out;
}

// The biggest ordinary window of this process.
HWND find_game()
{
    struct Best {
        HWND window = nullptr;
        LONGLONG area = 0;
    } best;
    ::EnumWindows(
        [](HWND window, LPARAM to) -> BOOL {
            DWORD process = 0u;
            ::GetWindowThreadProcessId(window, &process);
            constexpr LONG_PTR kOverlay = WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
            RECT r{};
            if (process != ::GetCurrentProcessId() || !::IsWindowVisible(window) || ::IsIconic(window) ||
                (::GetWindowLongPtrW(window, GWL_EXSTYLE) & kOverlay) != 0 || !::GetClientRect(window, &r))
                return TRUE;
            auto& it = *reinterpret_cast<Best*>(to);
            const LONGLONG area = LONGLONG{r.right} * r.bottom;
            if (r.right >= 320 && r.bottom >= 200 && area > it.area)
                it = {window, area};
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&best));
    return best.window;
}

// Right above the game, and so below whatever covers the game.
void stack(HWND panel, HWND game)
{
    HWND above = ::GetWindow(game, GW_HWNDPREV);
    for (HWND it = above; it; it = ::GetWindow(it, GW_HWNDPREV)) {
        if (it == panel) // nothing visible between the two needs to change
            return;
    }
    const bool top = (::GetWindowLongPtrW(game, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (!above || (!top && (::GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0))
        above = top ? HWND_TOPMOST : HWND_TOP;
    ::SetWindowPos(panel, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM w, LPARAM l)
{
    if (message == WM_NCHITTEST)
        return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    return ::DefWindowProcW(window, message, w, l);
}

void use_real_pixels()
{
    using Set = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (const HMODULE user = ::GetModuleHandleW(L"user32.dll")) {
        if (const auto set = reinterpret_cast<Set>(reinterpret_cast<void*>(::GetProcAddress(user, "SetThreadDpiAwarenessContext"))))
            (void)set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
}

} // namespace

PanelWindow::PanelWindow(std::function<View()> view) : view_(std::move(view)), thread_([this] { run(); }) {}

PanelWindow::~PanelWindow()
{
    stop_.store(true);
    thread_.join();
}

void PanelWindow::run()
{
    use_real_pixels();
    HMODULE module = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&on_message), &module);
    ULONG_PTR gdi = 0u;
    const Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&gdi, &input, nullptr) != Gdiplus::Ok)
        return;
    WNDCLASSEXW type{};
    type.cbSize = sizeof(type);
    type.lpfnWndProc = &on_message;
    type.hInstance = module;
    type.lpszClassName = kClass;
    ::RegisterClassExW(&type);
    HWND window = nullptr, game = nullptr;
    ULONGLONG look_at = 0u;
    bool shown = false;
    float alpha = -1.0f;
    std::unique_ptr<Picture> picture;
    std::shared_ptr<const Panel> painted;
    SIZE painted_for{};
    bool painted_right = false;
    POINT inside{}, placed{};
    const auto hide = [&] {
        if (std::exchange(shown, false))
            ::ShowWindow(window, SW_HIDE);
    };
    try {
        while (!stop_.load()) {
            for (MSG m{}; ::PeekMessageW(&m, nullptr, 0u, 0u, PM_REMOVE);)
                ::DispatchMessageW(&m);
            if (const ULONGLONG now = ::GetTickCount64(); now >= look_at || !::IsWindow(game)) {
                game = find_game();
                look_at = now + 500u;
            }
            RECT area{};
            const bool there = game && !::IsIconic(game) && ::GetClientRect(game, &area) && area.right > 0 && area.bottom > 0;
            ready_.store(there);
            const View view = view_();
            if (!there || !view.panel || view.alpha <= 0.0f) {
                hide();
                ::Sleep(50u);
                continue;
            }
            if (!window) {
                window = ::CreateWindowExW(kStyle, kClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, module, nullptr);
                if (!window)
                    break;
            }
            POINT corner{};
            ::ClientToScreen(game, &corner);
            const bool repaint = view.panel != painted || area.right != painted_for.cx || area.bottom != painted_for.cy ||
                                 view.right != painted_right;
            if (repaint) {
                painted = view.panel;
                painted_for = {area.right, area.bottom};
                painted_right = view.right;
                picture = paint(*painted, painted_right, painted_for, inside);
            }
            if (!picture) {
                hide();
                ::Sleep(50u);
                continue;
            }
            POINT at{corner.x + inside.x, corner.y + inside.y};
            if (repaint || at.x != placed.x || at.y != placed.y || view.alpha != alpha) {
                BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(std::lround(std::clamp(view.alpha, 0.0f, 1.0f) * 255.0f)),
                                    AC_SRC_ALPHA};
                POINT from{};
                if (!::UpdateLayeredWindow(window, nullptr, &at, &picture->size, picture->dc, &from, 0u, &blend, ULW_ALPHA))
                    break;
                placed = at;
                alpha = view.alpha;
            }
            if (!std::exchange(shown, true))
                ::ShowWindow(window, SW_SHOWNOACTIVATE);
            stack(window, game);
            ::Sleep(16u);
        }
    } catch (...) { // no memory: the game's messages take over
    }
    ready_.store(false);
    if (window)
        ::DestroyWindow(window);
    ::UnregisterClassW(kClass, module);
    picture.reset();
    Gdiplus::GdiplusShutdown(gdi);
}

} // namespace top2000
