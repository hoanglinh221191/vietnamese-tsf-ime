#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <richedit.h>
#include <shellapi.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <winhttp.h>
#include <wtsapi32.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>
namespace Gdiplus {
    using std::min;
    using std::max;
}
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "wtsapi32.lib")
#include "resources.h"
#include "config.hpp"
#include "tray_ipc.hpp"
#include "tray_config_cache.hpp"
#include "logger.hpp"
#include "dialog_layout.hpp"
#include "shorthand_template.hpp"
#include "tray_click_state.hpp"
#include "global_hotkey_state.hpp"
#include "hotkey_toggle_state.hpp"
#include "tray_glyph.hpp"
#include "key_translation.hpp"
#include "setup_actions.hpp"
#include "setup_commands.hpp"

using namespace vn_ime;

extern std::wstring g_lastActiveProcessName;
extern std::wstring g_lastActiveProcessPath;

namespace {

TrayConfigCache g_trayConfigCache;

struct GdiplusScope {
    ULONG_PTR token = 0;
    GdiplusScope() noexcept {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&token, &input, nullptr);
    }
    ~GdiplusScope() noexcept {
        if (token) {
            Gdiplus::GdiplusShutdown(token);
        }
    }
    GdiplusScope(const GdiplusScope&) = delete;
    GdiplusScope& operator=(const GdiplusScope&) = delete;
};

constexpr DWORD kDwmUseImmersiveDarkMode = 20;
constexpr DWORD kDwmWindowCornerPreference = 33;
constexpr DWORD kDwmSystemBackdropType = 38;
constexpr DWORD kDwmCornerRound = 2;
constexpr DWORD kDwmBackdropNone = 1;
constexpr DWORD kDwmBackdropMainWindow = 2;
constexpr DWORD kDwmBackdropTransientWindow = 3;

struct UiPalette {
    COLORREF background;
    COLORREF surface;
    COLORREF input_surface;
    COLORREF input_surface_hover;
    COLORREF border;
    COLORREF border_hover;
    COLORREF accent;
    COLORREF accent_hover;
    COLORREF text;
    COLORREF secondary_text;
    COLORREF disabled_text;
    COLORREF warning_text;
};

constexpr UiPalette kLightPalette{
    RGB(250, 250, 250), RGB(235, 235, 235), RGB(218, 218, 218), RGB(230, 230, 230),
    RGB(184, 184, 184), RGB(165, 165, 165), RGB(0, 103, 184), RGB(0, 120, 215),
    RGB(26, 26, 26), RGB(55, 55, 55), RGB(128, 128, 128),
    RGB(164, 38, 44)};
constexpr UiPalette kDarkPalette{
    RGB(17, 17, 17), RGB(42, 42, 42), RGB(56, 56, 56), RGB(74, 74, 74),
    RGB(82, 82, 82), RGB(105, 105, 105), RGB(0, 120, 215), RGB(0, 145, 245),
    RGB(248, 248, 248), RGB(224, 224, 224), RGB(140, 140, 140),
    RGB(255, 153, 164)};

HFONT g_uiFont = nullptr;
HFONT g_sectionFont = nullptr;
HFONT g_supportingFont = nullptr;
HFONT g_methodButtonFont = nullptr;
HBRUSH g_lightBackgroundBrush = nullptr;
HBRUSH g_lightSurfaceBrush = nullptr;
HBRUSH g_lightInputBrush = nullptr;
HBRUSH g_darkBackgroundBrush = nullptr;
HBRUSH g_darkSurfaceBrush = nullptr;
HBRUSH g_darkInputBrush = nullptr;
bool g_uiDarkMode = false;
bool g_uiHighContrast = false;
bool g_uiStyleRefreshInProgress = false;

inline constexpr UINT_PTR kShorthandSyntaxTimerId = 41;
inline constexpr UINT kShorthandRecolorMessage = WM_APP + 41;
inline constexpr UINT_PTR kAccentToggleSubclassId = 0x4E4B;
inline constexpr UINT_PTR kStableActionButtonSubclassId = 0x4E4C;

struct MainDialogChildLayout {
    HWND hwnd = nullptr;
    RECT original_rect{};
    bool footer = false;
    bool initially_visible = true;
};

struct MainDialogLayoutState {
    HWND hwnd = nullptr;
    int original_client_height = 0;
    int original_footer_top = 0;
    int footer_top = 0;
    int max_scroll = 0;
    int scroll_offset = 0;
    std::vector<MainDialogChildLayout> children;
};

MainDialogLayoutState g_mainDialogLayout;

struct MainFuzzyInputState {
    DWORD pending_flags = 0;
};

struct FuzzyInputDialogState {
    DWORD flags = 0;
    bool english = false;
};

UINT GetWindowDpiCompat(HWND hwnd) noexcept;

bool IsMainDialogFooterControl(HWND dialog, HWND child) noexcept {
    return child == GetDlgItem(dialog, IDC_STATIC_FOOTER_SEPARATOR) ||
           child == GetDlgItem(dialog, IDC_STATIC_VERSION) ||
           child == GetDlgItem(dialog, IDCANCEL) ||
           child == GetDlgItem(dialog, IDAPPLY) ||
           child == GetDlgItem(dialog, IDOK);
}

void CaptureMainDialogLayout(HWND hwnd) {
    g_mainDialogLayout = {};
    g_mainDialogLayout.hwnd = hwnd;

    RECT client{};
    GetClientRect(hwnd, &client);
    g_mainDialogLayout.original_client_height = client.bottom;

    HWND separator = GetDlgItem(hwnd, IDC_STATIC_FOOTER_SEPARATOR);
    RECT separator_rect{};
    if (separator) {
        GetWindowRect(separator, &separator_rect);
        MapWindowPoints(
            nullptr, hwnd, reinterpret_cast<POINT*>(&separator_rect), 2);
        g_mainDialogLayout.original_footer_top = separator_rect.top;
    } else {
        g_mainDialogLayout.original_footer_top = client.bottom;
    }

    for (HWND child = GetWindow(hwnd, GW_CHILD); child;
         child = GetWindow(child, GW_HWNDNEXT)) {
        RECT rect{};
        GetWindowRect(child, &rect);
        MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&rect), 2);
        const bool footer = IsMainDialogFooterControl(hwnd, child);
        g_mainDialogLayout.children.push_back({
            .hwnd = child,
            .original_rect = rect,
            .footer = footer,
            .initially_visible = ShouldKeepDialogTemplateChildVisible(
                footer,
                (GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) != 0),
        });
    }
}

void ApplyMainDialogViewport(HWND hwnd) {
    if (g_mainDialogLayout.hwnd != hwnd) {
        return;
    }

    RECT client{};
    GetClientRect(hwnd, &client);
    const DialogVerticalFit fit = ComputeDialogVerticalFit(
        g_mainDialogLayout.original_client_height,
        g_mainDialogLayout.original_footer_top, client.bottom);
    g_mainDialogLayout.footer_top = fit.footer_top;
    g_mainDialogLayout.max_scroll = fit.max_scroll;
    g_mainDialogLayout.scroll_offset = (std::clamp)(
        g_mainDialogLayout.scroll_offset, 0, fit.max_scroll);

    SCROLLINFO scroll_info{};
    scroll_info.cbSize = sizeof(scroll_info);
    scroll_info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    scroll_info.nMin = 0;
    scroll_info.nPage = static_cast<UINT>((std::max)(1, fit.footer_top));
    scroll_info.nMax = fit.max_scroll +
        static_cast<int>(scroll_info.nPage) - 1;
    scroll_info.nPos = g_mainDialogLayout.scroll_offset;
    SetScrollInfo(hwnd, SB_VERT, &scroll_info, TRUE);

    if (fit.max_scroll == 0 &&
        client.bottom == g_mainDialogLayout.original_client_height) {
        RedrawWindow(
            hwnd, nullptr, nullptr,
            RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN |
                RDW_UPDATENOW);
        return;
    }

    SendMessageW(hwnd, WM_SETREDRAW, FALSE, 0);
    for (const auto& child : g_mainDialogLayout.children) {
        const int width = child.original_rect.right - child.original_rect.left;
        const int height = child.original_rect.bottom - child.original_rect.top;
        const int top = child.footer
            ? fit.footer_top +
                  (child.original_rect.top -
                   g_mainDialogLayout.original_footer_top)
            : child.original_rect.top - g_mainDialogLayout.scroll_offset;
        const bool in_content_view =
            child.footer ||
            (top >= 0 && top + height <= fit.footer_top);
        const bool should_show = child.initially_visible && in_content_view;
        SetWindowPos(
            child.hwnd, nullptr, child.original_rect.left, top, width, height,
            SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW |
                (should_show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
    SendMessageW(hwnd, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(
        hwnd, nullptr, nullptr,
        RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void FitMainDialogToWorkArea(HWND hwnd) {
    CaptureMainDialogLayout(hwnd);

    RECT window_rect{};
    GetWindowRect(hwnd, &window_rect);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!monitor || !GetMonitorInfoW(monitor, &monitor_info)) {
        return;
    }

    const int margin = MulDiv(8, static_cast<int>(GetWindowDpiCompat(hwnd)), 96);
    const int available_width =
        (std::max)(1, static_cast<int>(
            monitor_info.rcWork.right - monitor_info.rcWork.left) - 2 * margin);
    const int available_height =
        (std::max)(1, static_cast<int>(
            monitor_info.rcWork.bottom - monitor_info.rcWork.top) - 2 * margin);
    const int current_width = window_rect.right - window_rect.left;
    const int current_height = window_rect.bottom - window_rect.top;
    const int fitted_width = (std::min)(current_width, available_width);
    const int fitted_height = (std::min)(current_height, available_height);
    const int left = monitor_info.rcWork.left +
        ((monitor_info.rcWork.right - monitor_info.rcWork.left) - fitted_width) / 2;
    const int top = monitor_info.rcWork.top +
        ((monitor_info.rcWork.bottom - monitor_info.rcWork.top) - fitted_height) / 2;

    const bool needs_scroll = fitted_height < current_height;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    style = needs_scroll ? (style | WS_VSCROLL) : (style & ~WS_VSCROLL);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    SetWindowPos(
        hwnd, nullptr, left, top, fitted_width, fitted_height,
        SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
    ApplyMainDialogViewport(hwnd);
}

void ScrollMainDialog(HWND hwnd, int requested_offset) {
    if (g_mainDialogLayout.hwnd != hwnd ||
        g_mainDialogLayout.max_scroll == 0) {
        return;
    }
    const int next_offset = (std::clamp)(
        requested_offset, 0, g_mainDialogLayout.max_scroll);
    if (next_offset == g_mainDialogLayout.scroll_offset) {
        return;
    }
    g_mainDialogLayout.scroll_offset = next_offset;
    ApplyMainDialogViewport(hwnd);
}

DWORD ReadPersonalizeDword(const wchar_t* value_name, DWORD fallback) noexcept {
    DWORD value = fallback;
    DWORD value_size = sizeof(value);
    if (RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            value_name, RRF_RT_REG_DWORD, nullptr, &value,
            &value_size) != ERROR_SUCCESS) {
        return fallback;
    }
    return value;
}

bool IsHighContrastEnabled() noexcept {
    HIGHCONTRASTW high_contrast{};
    high_contrast.cbSize = sizeof(high_contrast);
    return SystemParametersInfoW(
               SPI_GETHIGHCONTRAST, sizeof(high_contrast), &high_contrast, 0) &&
        (high_contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

UINT GetWindowDpiCompat(HWND hwnd) noexcept {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto get_dpi_for_window = user32
        ? reinterpret_cast<GetDpiForWindowFn>(
              GetProcAddress(user32, "GetDpiForWindow"))
        : nullptr;
    if (get_dpi_for_window) {
        const UINT dpi = get_dpi_for_window(hwnd);
        if (dpi != 0) {
            return dpi;
        }
    }

    HDC screen_dc = GetDC(hwnd);
    const UINT dpi = screen_dc
        ? static_cast<UINT>(GetDeviceCaps(screen_dc, LOGPIXELSY))
        : 96u;
    if (screen_dc) {
        ReleaseDC(hwnd, screen_dc);
    }
    return dpi == 0 ? 96u : dpi;
}

HFONT CreateUiFont(HWND hwnd, int point_size, LONG weight) noexcept {
    LOGFONTW log_font{};
    log_font.lfHeight = -MulDiv(
        point_size, static_cast<int>(GetWindowDpiCompat(hwnd)), 72);
    log_font.lfWeight = weight;
    log_font.lfCharSet = DEFAULT_CHARSET;
    log_font.lfOutPrecision = OUT_DEFAULT_PRECIS;
    log_font.lfClipPrecision = CLIP_DEFAULT_PRECIS;
    log_font.lfQuality = CLEARTYPE_QUALITY;
    log_font.lfPitchAndFamily = DEFAULT_PITCH | FF_SWISS;
    wcscpy_s(log_font.lfFaceName, L"Segoe UI");
    return CreateFontIndirectW(&log_font);
}

void EnsureModernUiResources(HWND hwnd) noexcept {
    if (!g_uiFont) {
        g_uiFont = CreateUiFont(hwnd, 10, FW_NORMAL);
    }
    if (!g_sectionFont) {
        g_sectionFont = CreateUiFont(hwnd, 11, FW_SEMIBOLD);
    }
    if (!g_supportingFont) {
        g_supportingFont = CreateUiFont(hwnd, 9, FW_NORMAL);
    }
    if (!g_methodButtonFont) {
        g_methodButtonFont = CreateUiFont(hwnd, 10, FW_SEMIBOLD);
    }
    if (!g_lightBackgroundBrush) {
        g_lightBackgroundBrush = CreateSolidBrush(kLightPalette.background);
        g_lightSurfaceBrush = CreateSolidBrush(kLightPalette.surface);
        g_lightInputBrush = CreateSolidBrush(kLightPalette.input_surface);
        g_darkBackgroundBrush = CreateSolidBrush(kDarkPalette.background);
        g_darkSurfaceBrush = CreateSolidBrush(kDarkPalette.surface);
        g_darkInputBrush = CreateSolidBrush(kDarkPalette.input_surface);
        g_uiHighContrast = IsHighContrastEnabled();
        g_uiDarkMode = !g_uiHighContrast &&
            ReadPersonalizeDword(L"AppsUseLightTheme", 1) == 0;
    }
}

void DestroyModernUiResources() noexcept {
    if (g_uiFont) DeleteObject(g_uiFont);
    if (g_sectionFont) DeleteObject(g_sectionFont);
    if (g_supportingFont) DeleteObject(g_supportingFont);
    if (g_methodButtonFont) DeleteObject(g_methodButtonFont);
    if (g_lightBackgroundBrush) DeleteObject(g_lightBackgroundBrush);
    if (g_lightSurfaceBrush) DeleteObject(g_lightSurfaceBrush);
    if (g_lightInputBrush) DeleteObject(g_lightInputBrush);
    if (g_darkBackgroundBrush) DeleteObject(g_darkBackgroundBrush);
    if (g_darkSurfaceBrush) DeleteObject(g_darkSurfaceBrush);
    if (g_darkInputBrush) DeleteObject(g_darkInputBrush);
    g_uiFont = nullptr;
    g_sectionFont = nullptr;
    g_supportingFont = nullptr;
    g_methodButtonFont = nullptr;
    g_lightBackgroundBrush = nullptr;
    g_lightSurfaceBrush = nullptr;
    g_lightInputBrush = nullptr;
    g_darkBackgroundBrush = nullptr;
    g_darkSurfaceBrush = nullptr;
    g_darkInputBrush = nullptr;
}

const UiPalette& CurrentUiPalette() noexcept {
    return g_uiDarkMode ? kDarkPalette : kLightPalette;
}

HBRUSH CurrentBackgroundBrush() noexcept {
    if (g_uiHighContrast) {
        return GetSysColorBrush(COLOR_BTNFACE);
    }
    return g_uiDarkMode ? g_darkBackgroundBrush : g_lightBackgroundBrush;
}

HBRUSH CurrentSurfaceBrush() noexcept {
    if (g_uiHighContrast) {
        return GetSysColorBrush(COLOR_WINDOW);
    }
    return g_uiDarkMode ? g_darkSurfaceBrush : g_lightSurfaceBrush;
}

HBRUSH CurrentInputBrush() noexcept {
    if (g_uiHighContrast) {
        return GetSysColorBrush(COLOR_WINDOW);
    }
    return g_uiDarkMode ? g_darkInputBrush : g_lightInputBrush;
}

// Panels that exist only to carry a rectangle. The dialog paints the surface
// itself, in DrawDialogSurfaceMarkers, so these controls are hidden the moment
// the window comes up - the dialog has WS_CLIPCHILDREN, and a visible static
// that paints nothing cuts its own rectangle out of the dialog's background and
// leaves a black hole with everything behind it invisible.
//
// The size is deduced. It was written out, and a panel added without counting
// again is exactly the mistake that produces that black hole.
constexpr auto kSurfaceMarkerIds = std::to_array({
    IDC_PANEL_METHOD,
    IDC_PANEL_NAV,
    IDC_PANEL_OPTIONS,
    IDC_PANEL_UTILITIES,
    IDC_PANEL_APP_PROFILES,
    IDC_PANEL_HOTKEY,
    IDC_PANEL_STARTUP,
    IDC_PANEL_SHORTHAND_VARIABLES,
    IDC_PANEL_SHORTHAND_HELP,
    IDC_STATIC_DIRECT_DESC,
    IDC_STATIC_NATIVE_CLASSES,
    IDC_STATIC_ENTER_APPS,
});

void HideSurfaceLayoutMarkers(HWND hwnd) noexcept {
    for (const int control_id : kSurfaceMarkerIds) {
        if (HWND marker = GetDlgItem(hwnd, control_id)) {
            ShowWindow(marker, SW_HIDE);
        }
    }
}

bool GetChildRectInParent(
    HWND parent, int control_id, RECT& rect) noexcept {
    HWND child = GetDlgItem(parent, control_id);
    if (!child || !GetWindowRect(child, &rect)) {
        return false;
    }
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&rect), 2);
    return true;
}

int ScaleUi(HWND hwnd, int value) noexcept {
    return MulDiv(value, static_cast<int>(GetWindowDpiCompat(hwnd)), 96);
}

void DrawSmoothRoundedRect(
    HDC dc, const RECT& rect, int radius,
    COLORREF fill_color, COLORREF border_color, float border_width = 1.0f,
    BYTE fill_alpha = 255) noexcept {
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);

    const float half_pen = border_width * 0.5f;
    const float x = static_cast<float>(rect.left) + half_pen;
    const float y = static_cast<float>(rect.top) + half_pen;
    const float w = static_cast<float>(rect.right - rect.left) - border_width;
    const float h = static_cast<float>(rect.bottom - rect.top) - border_width;

    if (w <= 0.0f || h <= 0.0f) {
        return;
    }

    float diameter = static_cast<float>(radius * 2);
    if (diameter > h) diameter = h;
    if (diameter > w) diameter = w;

    Gdiplus::GraphicsPath path;
    path.AddArc(x, y, diameter, diameter, 180.0f, 90.0f);
    path.AddArc(x + w - diameter, y, diameter, diameter, 270.0f, 90.0f);
    path.AddArc(x + w - diameter, y + h - diameter, diameter, diameter, 0.0f, 90.0f);
    path.AddArc(x, y + h - diameter, diameter, diameter, 90.0f, 90.0f);
    path.CloseFigure();

    Gdiplus::SolidBrush fill_brush(Gdiplus::Color(
        fill_alpha, GetRValue(fill_color), GetGValue(fill_color), GetBValue(fill_color)));
    graphics.FillPath(&fill_brush, &path);

    Gdiplus::Pen border_pen(Gdiplus::Color(
        255, GetRValue(border_color), GetGValue(border_color), GetBValue(border_color)), border_width);
    graphics.DrawPath(&border_pen, &path);
}

void DrawRoundedSurfaceWithColors(
    HWND hwnd, HDC dc, const RECT& rect,
    COLORREF fill_color, COLORREF border_color) noexcept {
    if (g_uiHighContrast) {
        FillRect(dc, &rect, CurrentSurfaceBrush());
        FrameRect(dc, &rect, GetSysColorBrush(COLOR_WINDOWFRAME));
        return;
    }

    const int radius = ScaleUi(hwnd, 8);
    DrawSmoothRoundedRect(dc, rect, radius, fill_color, border_color, 1.0f, 255);
}

void DrawRoundedSurface(HWND hwnd, HDC dc, const RECT& rect) noexcept {
    const UiPalette& palette = CurrentUiPalette();
    DrawRoundedSurfaceWithColors(
        hwnd, dc, rect, palette.surface, palette.border);
}

void DrawInformationSurface(HWND hwnd, HDC dc, const RECT& rect) noexcept {
    const COLORREF fill = g_uiDarkMode
        ? RGB(218, 218, 218)
        : RGB(235, 235, 235);
    const COLORREF border = g_uiDarkMode
        ? RGB(184, 184, 184)
        : RGB(202, 202, 202);
    DrawRoundedSurfaceWithColors(hwnd, dc, rect, fill, border);
}

void DrawUiText(
    HDC dc, const std::wstring& text, RECT rect, HFONT font,
    COLORREF color, UINT format) noexcept {
    HGDIOBJ old_font = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.length()), &rect, format);
    if (old_font) {
        SelectObject(dc, old_font);
    }
}

std::wstring CurrentShorthandDateText() {
    SYSTEMTIME local_time{};
    GetLocalTime(&local_time);
    return FormatShorthandDate(
               local_time.wDay, local_time.wMonth, local_time.wYear)
        .value_or(L"--/--/----");
}

std::wstring CurrentShorthandTimeText() {
    SYSTEMTIME local_time{};
    GetLocalTime(&local_time);
    return FormatShorthandTime(local_time.wHour, local_time.wMinute)
        .value_or(L"--:--");
}

std::wstring CurrentShorthandWeekdayText(bool vietnamese) {
    SYSTEMTIME local_time{};
    GetLocalTime(&local_time);
    if (vietnamese) {
        const auto value = FormatShorthandWeekday(local_time.wDayOfWeek);
        return value ? std::wstring(*value) : L"-";
    }
    static constexpr std::array<const wchar_t*, 7> kEnglishWeekdays{
        L"Sunday", L"Monday", L"Tuesday", L"Wednesday",
        L"Thursday", L"Friday", L"Saturday"};
    return local_time.wDayOfWeek < kEnglishWeekdays.size()
        ? kEnglishWeekdays[local_time.wDayOfWeek]
        : L"-";
}

void DrawShorthandVariablesPanel(
    HWND hwnd, HDC dc, const RECT& rect, bool vietnamese) noexcept {
    DrawInformationSurface(hwnd, dc, rect);
    const UiPalette& palette = CurrentUiPalette();
    const COLORREF information_text = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWTEXT)
        : RGB(28, 28, 28);
    const COLORREF information_secondary = g_uiHighContrast
        ? GetSysColor(COLOR_GRAYTEXT)
        : RGB(78, 78, 78);
    const int inset = ScaleUi(hwnd, 12);
    const int title_height = ScaleUi(hwnd, 24);
    RECT title_rect{
        rect.left + inset, rect.top + ScaleUi(hwnd, 7),
        rect.right - inset, rect.top + title_height};
    DrawUiText(
        dc, vietnamese ? L"Biến và kết quả" : L"Variables and results",
        title_rect, g_sectionFont, information_text,
        DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);

    const std::array<std::pair<const wchar_t*, std::wstring>, 10> rows{{
        {L"{{DATE}}", CurrentShorthandDateText()},
        {L"{{DD/MM/YYYY}}", CurrentShorthandDateText()},
        {L"{{TIME}}", CurrentShorthandTimeText()},
        {L"{{WEEKDAY}}", CurrentShorthandWeekdayText(vietnamese)},
        {L"{{UUID}}", L"8c21...4a90"},
        {L"{{CLIPBOARD}}", vietnamese ? L"nội dung đã sao chép" : L"copied text"},
        {L"{{SELECTION}}", vietnamese ? L"văn bản đang chọn" : L"selected text"},
        {L"{{CURSOR}}", vietnamese ? L"vị trí gõ tiếp" : L"next typing position"},
        {L"{{NEWLINE}}", vietnamese ? L"xuống dòng" : L"new line"},
        {L"{{TAB}}", vietnamese ? L"thụt dòng" : L"tab"},
    }};

    const int row_height = ScaleUi(hwnd, 20);
    int top = rect.top + ScaleUi(hwnd, 29);
    const int arrow_left = rect.left + ((rect.right - rect.left) * 52) / 100;
    const int value_left = rect.left + ((rect.right - rect.left) * 59) / 100;
    for (const auto& [tag, value] : rows) {
        RECT tag_rect{
            rect.left + inset, top, arrow_left - ScaleUi(hwnd, 5),
            top + row_height};
        DrawUiText(
            dc, tag, tag_rect, g_supportingFont, palette.accent_hover,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        RECT arrow_rect{
            arrow_left, top, value_left - ScaleUi(hwnd, 3),
            top + row_height};
        DrawUiText(
            dc, L"→", arrow_rect, g_supportingFont, information_secondary,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        RECT value_rect{
            value_left, top, rect.right - inset, top + row_height};
        DrawUiText(
            dc, value, value_rect, g_supportingFont, information_text,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        top += row_height;
    }
}

void DrawShorthandHelpPanel(
    HWND hwnd, HDC dc, const RECT& rect, bool vietnamese) noexcept {
    DrawInformationSurface(hwnd, dc, rect);
    const COLORREF information_text = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWTEXT)
        : RGB(28, 28, 28);
    const int inset = ScaleUi(hwnd, 12);
    RECT title_rect{
        rect.left + inset, rect.top + ScaleUi(hwnd, 7),
        rect.right - inset, rect.top + ScaleUi(hwnd, 25)};
    DrawUiText(
        dc, vietnamese ? L"Hướng dẫn" : L"Quick guide", title_rect,
        g_sectionFont, information_text,
        DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    // Space was the only key named here, though Enter, Tab and punctuation
    // expand a key as well.
    static_assert(vn_ime::MAX_SHORTHAND_RULES == 4096,
                  "the guide below says 4.096 rules");
    const std::array<const wchar_t*, 6> vi_lines{
        L"• Mỗi dòng: phím=nội dung",
        L"• Bung bằng Space, Enter, Tab, dấu câu",
        L"• Bôi đen rồi gõ mã dùng SELECTION",
        L"• CURSOR đặt vị trí gõ tiếp",
        L"• Dấu | thêm TRIM, UPPER hoặc LOWER",
        L"• Tối đa 4.096 quy tắc"};
    const std::array<const wchar_t*, 6> en_lines{
        L"• One line: key=text",
        L"• Space, Enter, Tab or punctuation expands",
        L"• Select text, then type a SELECTION key",
        L"• CURSOR marks where typing continues",
        L"• | adds TRIM, UPPER, or LOWER",
        L"• Up to 4,096 rules"};
    const int row_height = ScaleUi(hwnd, 20);
    int top = rect.top + ScaleUi(hwnd, 30);
    for (size_t i = 0; i < vi_lines.size(); ++i) {
        RECT line_rect{
            rect.left + inset, top, rect.right - inset, top + row_height};
        DrawUiText(
            dc, vietnamese ? vi_lines[i] : en_lines[i], line_rect,
            g_supportingFont, information_text,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        top += row_height;
    }
}

// The whole guide, behind the shorthand window's Guide button. It used to be
// written into two static controls the dialog never had, so nobody saw it.
const wchar_t* ShorthandGuideText(bool vietnamese) noexcept {
    return vietnamese
        ? L"1. Mỗi dòng là một quy tắc: phím=nội dung. Tối đa 4.096 quy tắc.\n"
          L"    Ví dụ: ko=không\n\n"
          L"2. Gõ phím rồi nhấn Space, Enter, Tab hoặc một dấu câu (. , ? ! ...) để bung.\n\n"
          L"3. Chữ hoa theo cách gõ phím: ko ra không, Ko ra Không, KO ra KHÔNG. "
          L"Phím một chữ cũng vậy: k ra không, K ra Không.\n\n"
          L"4. Bung bằng Space mà không đúng ý: nhấn Backspace ngay (trong 10 giây) "
          L"để lấy lại phím đã gõ.\n\n"
          L"5. Ngày, giờ: {{DATE}}, {{DD/MM/YYYY}}, {{TIME}}, {{WEEKDAY}}. "
          L"Mã ngẫu nhiên: {{UUID}}.\n\n"
          L"6. Nội dung đã sao chép: {{CLIPBOARD}}; thêm |TRIM, |UPPER hoặc |LOWER để bỏ "
          L"khoảng trắng hai đầu, viết hoa hoặc viết thường.\n\n"
          L"7. {{SELECTION}} lấy phần đang bôi đen: bôi đen rồi gõ phím ngay, đừng di "
          L"chuyển con trỏ. Ví dụ: wrap=[{{SELECTION}}]{{CURSOR}}\n\n"
          L"8. {{CURSOR}} là chỗ con trỏ đứng sau khi bung; mỗi quy tắc dùng tối đa một lần.\n\n"
          L"9. {{NEWLINE}} xuống dòng, {{TAB}} thụt dòng. Tên biến phải viết HOA đúng như trên.\n\n"
          L"Dòng trống, hoặc dòng bắt đầu bằng # hay ;, là ghi chú.\n\n"
          L"Phím được so với chữ hiện ra khi gõ: trong Telex, dd hiện ra đ, nên quy tắc "
          L"dd=... không bung.\n\n"
          L"Gõ tắt không bung khi Neokey đang ở tiếng Anh, trong ô mật khẩu, thanh địa chỉ "
          L"trình duyệt và cửa sổ dòng lệnh."
        : L"1. One rule per line: key=text. Up to 4,096 rules.\n"
          L"    Example: brb=be right back\n\n"
          L"2. Type the key, then press Space, Enter, Tab or a punctuation mark (. , ? ! ...) "
          L"to expand it.\n\n"
          L"3. The text follows the case you type the key in: brb gives be right back, "
          L"Brb Be right back, BRB BE RIGHT BACK. A one-letter key too: k gives không, "
          L"K Không.\n\n"
          L"4. Expanded with Space and not what you wanted? Press Backspace straight away "
          L"(within 10 seconds) to get the key back.\n\n"
          L"5. Date and time: {{DATE}}, {{DD/MM/YYYY}}, {{TIME}}, {{WEEKDAY}}. "
          L"Random ID: {{UUID}}.\n\n"
          L"6. Copied text: {{CLIPBOARD}}; add |TRIM, |UPPER or |LOWER to trim it, or set "
          L"it in capitals or small letters.\n\n"
          L"7. {{SELECTION}} takes the selected text: select, then type the key at once, "
          L"without moving the caret. Example: wrap=[{{SELECTION}}]{{CURSOR}}\n\n"
          L"8. {{CURSOR}} is where the caret stands after the expansion; at most one per rule.\n\n"
          L"9. {{NEWLINE}} starts a new line, {{TAB}} inserts a tab. Variable names are in "
          L"capitals, exactly as shown.\n\n"
          L"Blank lines, and lines starting with # or ;, are comments.\n\n"
          L"A key is matched against what appears as you type it: in Telex, dd appears as đ, "
          L"so a rule dd=... never expands.\n\n"
          L"Shorthand does not expand while Neokey is set to English, in password boxes, "
          L"in browser address bars or in console windows.";
}

void DrawDirectHelpPanel(
    HWND hwnd, HDC dc, const RECT& rect, bool vietnamese) noexcept {
    DrawInformationSurface(hwnd, dc, rect);
    const UiPalette& palette = CurrentUiPalette();
    const COLORREF information_text = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWTEXT)
        : RGB(28, 28, 28);
    const int inset = ScaleUi(hwnd, 12);
    const std::array<std::wstring, 6> lines = vietnamese
        ? std::array<std::wstring, 6>{
              L"Mỗi dòng nhập một tiến trình kèm chế độ. Ví dụ:",
              L"app.exe hoặc app.exe:inline   = Direct Inline, hoàn tác khi bấm ESC",
              L"app.exe:commit                 = Direct Commit, không chặn phím ESC",
              L"app.exe:sendkey                = gõ thẳng bằng phím giả, không tạo ô soạn thảo",
              L"app.exe:composition          = gõ như thường, bỏ phím giả Neokey tự chọn cho app",
              L"Mặc định: notepad++, explorer và filezilla tự hỗ trợ direct inline/commit."}
        : std::array<std::wstring, 6>{
              L"Enter one process and mode per line. Examples:",
              L"app.exe or app.exe:inline      = Direct Inline, reverted on ESC",
              L"app.exe:commit                 = Direct Commit, ESC is not eaten",
              L"app.exe:sendkey                = typed as real keys, no composition box",
              L"app.exe:composition          = typed normally, overriding Neokey's own real-key choice",
              L"Defaults: notepad++, explorer, and filezilla support direct modes automatically."};
    // Six rows in the same panel as the five before it.
    const int row_height = ScaleUi(hwnd, 17);
    int top = rect.top + ScaleUi(hwnd, 5);
    for (size_t i = 0; i < lines.size(); ++i) {
        RECT line_rect{
            rect.left + inset, top, rect.right - inset, top + row_height};
        DrawUiText(
            dc, lines[i], line_rect,
            i == 0 ? g_sectionFont : g_supportingFont,
            (i >= 1 && i <= 3) ? palette.accent : information_text,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        top += row_height;
    }
}

// Enter is eaten so the word can be committed first, and then handed back.
// Most hosts take it; a few act on the earlier answer and drop it, and there is
// no way to ask a host which it does - so this is the list a user adds to when
// they meet one.
void DrawEnterAppsHelpPanel(
    HWND hwnd, HDC dc, const RECT& rect, bool vietnamese) noexcept {
    DrawInformationSurface(hwnd, dc, rect);
    const UiPalette& palette = CurrentUiPalette();
    const COLORREF information_text = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWTEXT)
        : RGB(28, 28, 28);
    const int inset = ScaleUi(hwnd, 12);
    const std::array<std::wstring, 4> lines = vietnamese
        ? std::array<std::wstring, 4>{
              L"Ứng dụng phải bấm Enter hai lần sau khi gõ xong một từ. Mỗi dòng một tiến trình:",
              L"myapp.exe                      = trả phím Enter lại cho ứng dụng này",
              L"Chỉ thêm khi Enter đầu tiên không có tác dụng. Thêm thừa không gây lỗi.",
              L"Mặc định: Excel, LibreOffice, Telegram, Viber, Notepad++, PDF-XChange, Firefox."}
        : std::array<std::wstring, 4>{
              L"Programs where Enter has to be pressed twice after a word. One process per line:",
              L"myapp.exe                      = hand Enter back to this program",
              L"Add one only when the first Enter does nothing. An extra entry is harmless.",
              L"Defaults: Excel, LibreOffice, Telegram, Viber, Notepad++, PDF-XChange, Firefox."};
    const int row_height = ScaleUi(hwnd, 19);
    int top = rect.top + ScaleUi(hwnd, 5);
    for (size_t i = 0; i < lines.size(); ++i) {
        RECT line_rect{
            rect.left + inset, top, rect.right - inset, top + row_height};
        DrawUiText(
            dc, lines[i], line_rect,
            i == 0 ? g_sectionFont : g_supportingFont,
            i == 1 ? palette.accent : information_text,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        top += row_height;
    }
}

void DrawNativeClassesHelpPanel(
    HWND hwnd, HDC dc, const RECT& rect, bool vietnamese) noexcept {
    DrawInformationSurface(hwnd, dc, rect);
    const UiPalette& palette = CurrentUiPalette();
    const COLORREF information_text = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWTEXT)
        : RGB(28, 28, 28);
    const int inset = ScaleUi(hwnd, 12);
    const std::array<std::wstring, 5> lines = vietnamese
        ? std::array<std::wstring, 5>{
              L"Mỗi dòng nhập một lớp cửa sổ được giữ nguyên phím. Ví dụ:",
              L"SysListView32                  = danh sách file kiểu Windows",
              L"FileSmashDetailsView           = danh sách file của FileSmash",
              L"Ở những nơi đó, gõ một chữ cái là để nhảy tới mục, không phải soạn chữ.",
              L"Mặc định: các lớp của Windows và FileSmash đã được xử lý sẵn."}
        : std::array<std::wstring, 5>{
              L"Enter one window class per line, left entirely to the host. Examples:",
              L"SysListView32                  = a Windows file list",
              L"FileSmashDetailsView           = FileSmash's file list",
              L"There, a typed letter jumps to an item instead of starting a word.",
              L"Defaults: the Windows shell classes and FileSmash are handled already."};
    const int row_height = ScaleUi(hwnd, 19);
    int top = rect.top + ScaleUi(hwnd, 5);
    for (size_t i = 0; i < lines.size(); ++i) {
        RECT line_rect{
            rect.left + inset, top, rect.right - inset, top + row_height};
        DrawUiText(
            dc, lines[i], line_rect,
            i == 0 ? g_sectionFont : g_supportingFont,
            (i >= 1 && i <= 2) ? palette.accent : information_text,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        top += row_height;
    }
}

// Which list the Applications dialog is showing, 1-based, or 0 anywhere else.
// A stock tab control would have been the obvious answer and could not work:
// the help panels are painted onto the dialog itself at the rectangles of
// hidden markers, and a tab control is a child window that covers exactly that
// area. These are buttons the app already knows how to draw, so the dialog
// keeps painting underneath them.
constexpr const wchar_t* kAppListTabProperty = L"NeokeyAppListTab";

int CurrentAppListTab(HWND hwnd) noexcept {
    return static_cast<int>(
        reinterpret_cast<intptr_t>(GetPropW(hwnd, kAppListTabProperty)));
}

// The settings window is a column of features with one page beside it, so the
// pages are switched the way the app-list tabs already are: nothing moves, the
// controls of every other page are simply hidden. A dialog template cannot
// overlap two sets of controls without them all being visible at once, so the
// pages are laid out on top of one another and this decides which one is shown.
constexpr const wchar_t* kConfigPageProperty = L"NeokeyConfigPage";

int CurrentConfigPage(HWND hwnd) noexcept {
    return static_cast<int>(
        reinterpret_cast<intptr_t>(GetPropW(hwnd, kConfigPageProperty)));
}

constexpr int ConfigPageForButton(int control_id) noexcept {
    switch (control_id) {
        case IDC_BUTTON_NAV_CORRECTION: return 1;
        case IDC_BUTTON_NAV_TYPING: return 2;
        case IDC_BUTTON_NAV_UTILITIES: return 3;
        case IDC_BUTTON_NAV_APPS: return 4;
        case IDC_BUTTON_NAV_HOTKEY: return 5;
        default: return 0;
    }
}

constexpr int AppListTabForButton(int control_id) noexcept {
    switch (control_id) {
        case IDC_BUTTON_TAB_DIRECT: return 1;
        case IDC_BUTTON_TAB_CLASSES: return 2;
        case IDC_BUTTON_TAB_ENTER: return 3;
        default: return 0;
    }
}

void DrawDialogSurfaceMarkers(HWND hwnd, HDC dc) noexcept {
    for (const int control_id : {
             IDC_PANEL_METHOD,
             IDC_PANEL_NAV,
             IDC_PANEL_OPTIONS}) {
        RECT rect{};
        if (GetChildRectInParent(hwnd, control_id, rect)) {
            DrawRoundedSurface(hwnd, dc, rect);
        }
    }

    const bool vietnamese = GetWindowLongPtrW(hwnd, DWLP_USER) == 0;
    RECT rect{};
    if (GetChildRectInParent(
            hwnd, IDC_PANEL_SHORTHAND_VARIABLES, rect)) {
        DrawShorthandVariablesPanel(hwnd, dc, rect, vietnamese);
    }
    if (GetChildRectInParent(hwnd, IDC_PANEL_SHORTHAND_HELP, rect)) {
        DrawShorthandHelpPanel(hwnd, dc, rect, vietnamese);
    }
    const int tab = CurrentAppListTab(hwnd);
    const auto on_tab = [tab](int index) { return tab == 0 || tab == index; };
    if (on_tab(1) && GetChildRectInParent(hwnd, IDC_STATIC_DIRECT_DESC, rect)) {
        DrawDirectHelpPanel(hwnd, dc, rect, vietnamese);
    }
    if (on_tab(2) && GetChildRectInParent(hwnd, IDC_STATIC_NATIVE_CLASSES, rect)) {
        DrawNativeClassesHelpPanel(hwnd, dc, rect, vietnamese);
    }
    if (on_tab(3) && GetChildRectInParent(hwnd, IDC_STATIC_ENTER_APPS, rect)) {
        DrawEnterAppsHelpPanel(hwnd, dc, rect, vietnamese);
    }
}

constexpr bool IsStableActionButtonId(int control_id) noexcept {
    return control_id == IDC_BUTTON_SHORTHAND_TABLE ||
        control_id == IDC_BUTTON_DIRECT_APPS ||
        control_id == IDC_BUTTON_APP_PROFILES ||
        control_id == IDC_BUTTON_FUZZY_INPUT_CONFIG ||
        control_id == IDC_BUTTON_TAB_DIRECT ||
        control_id == IDC_BUTTON_TAB_CLASSES ||
        control_id == IDC_BUTTON_TAB_ENTER ||
        ConfigPageForButton(control_id) != 0;
}



void PaintAccentButton(
    HWND hwnd, HDC dc, const RECT& rect,
    bool checked, bool pressed, bool enabled, bool focused,
    bool hovered = false) noexcept {
    const UiPalette& palette = CurrentUiPalette();
    const int control_id = GetDlgCtrlID(hwnd);
    const COLORREF neutral_fill = g_uiHighContrast
        ? GetSysColor(COLOR_BTNFACE)
        : ((hovered && enabled) ? palette.input_surface_hover : palette.input_surface);
    const COLORREF pressed_fill = g_uiHighContrast
        ? GetSysColor(COLOR_3DSHADOW)
        : (g_uiDarkMode ? palette.surface : palette.border);
    const COLORREF accent_fill = g_uiHighContrast
        ? GetSysColor(COLOR_HIGHLIGHT)
        : ((pressed || hovered) ? palette.accent_hover : palette.accent);
    const COLORREF fill = checked
        ? accent_fill
        : (pressed ? pressed_fill : neutral_fill);
    const COLORREF border = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWFRAME)
        : (checked ? palette.accent_hover : ((hovered && enabled && !pressed) ? palette.border_hover : palette.border));

    FillRect(dc, &rect, CurrentSurfaceBrush());
    if (g_uiHighContrast) {
        HBRUSH fill_brush = CreateSolidBrush(fill);
        HBRUSH border_brush = CreateSolidBrush(border);
        FillRect(dc, &rect, fill_brush);
        FrameRect(dc, &rect, border_brush);
        DeleteObject(border_brush);
        DeleteObject(fill_brush);
    } else {
        const int radius = ScaleUi(hwnd, 5);
        DrawSmoothRoundedRect(dc, rect, radius, fill, border, 1.0f);
    }

    wchar_t label[128]{};
    GetWindowTextW(hwnd, label, ARRAYSIZE(label));
    const bool method_button =
        control_id == IDC_RADIO_TELEX ||
        control_id == IDC_RADIO_SIMPLE_TELEX ||
        control_id == IDC_RADIO_VNI;
    HFONT label_font = method_button ? g_methodButtonFont : g_uiFont;
    HGDIOBJ old_font = label_font
        ? SelectObject(dc, label_font)
        : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(
        dc,
        !enabled
            ? (g_uiHighContrast
                   ? GetSysColor(COLOR_GRAYTEXT)
                   : palette.disabled_text)
            : (checked
                   ? (g_uiHighContrast
                          ? GetSysColor(COLOR_HIGHLIGHTTEXT)
                          : RGB(255, 255, 255))
                   : (g_uiHighContrast
                          ? GetSysColor(COLOR_BTNTEXT)
                          : palette.text)));
    RECT text_rect = rect;
    DrawTextW(
        dc, label, -1, &text_rect,
        DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    if (focused) {
        RECT focus_rect = rect;
        InflateRect(&focus_rect, -ScaleUi(hwnd, 4), -ScaleUi(hwnd, 3));
        DrawFocusRect(dc, &focus_rect);
    }
    if (old_font) {
        SelectObject(dc, old_font);
    }
}

bool DrawStableActionButton(const DRAWITEMSTRUCT* draw_item) noexcept {
    if (!draw_item || draw_item->CtlType != ODT_BUTTON ||
        !IsStableActionButtonId(static_cast<int>(draw_item->CtlID))) {
        return false;
    }
    const bool hovered = GetPropW(draw_item->hwndItem, L"ButtonHover") != nullptr;
    const int tab = AppListTabForButton(static_cast<int>(draw_item->CtlID));
    const int page = ConfigPageForButton(static_cast<int>(draw_item->CtlID));
    const bool checked =
        (tab != 0 && CurrentAppListTab(GetParent(draw_item->hwndItem)) == tab) ||
        (page != 0 &&
         CurrentConfigPage(GetParent(draw_item->hwndItem)) == page);
    PaintAccentButton(
        draw_item->hwndItem, draw_item->hDC, draw_item->rcItem,
        checked,
        (draw_item->itemState & ODS_SELECTED) != 0,
        (draw_item->itemState & ODS_DISABLED) == 0,
        (draw_item->itemState & ODS_FOCUS) != 0,
        hovered);
    return true;
}

void PaintStableActionButton(HWND hwnd, HDC dc) noexcept {
    RECT rect{};
    GetClientRect(hwnd, &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) {
        return;
    }

    HDC mem_dc = CreateCompatibleDC(dc);
    HBITMAP mem_bmp = CreateCompatibleBitmap(dc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    const bool hovered = GetPropW(hwnd, L"ButtonHover") != nullptr;
    PaintAccentButton(
        hwnd, mem_dc, rect, false,
        (SendMessageW(hwnd, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0,
        IsWindowEnabled(hwnd) != FALSE,
        GetFocus() == hwnd,
        hovered);

    BitBlt(dc, 0, 0, width, height, mem_dc, 0, 0, SRCCOPY);

    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
}

LRESULT CALLBACK StableActionButtonProc(
    HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param,
    UINT_PTR subclass_id, DWORD_PTR) {
    switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            PaintStableActionButton(hwnd, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            PaintStableActionButton(
                hwnd, reinterpret_cast<HDC>(w_param));
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (IsWindowEnabled(hwnd) && !GetPropW(hwnd, L"ButtonHover")) {
                SetPropW(hwnd, L"ButtonHover", reinterpret_cast<HANDLE>(1));
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case WM_MOUSELEAVE: {
            if (GetPropW(hwnd, L"ButtonHover")) {
                RemovePropW(hwnd, L"ButtonHover");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case BM_SETSTATE:
        case WM_ENABLE: {
            if (!w_param && GetPropW(hwnd, L"ButtonHover")) {
                RemovePropW(hwnd, L"ButtonHover");
            }
            const LRESULT result =
                DefSubclassProc(hwnd, message, w_param, l_param);
            RedrawWindow(
                hwnd, nullptr, nullptr,
                RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
            return result;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP: {
            const LRESULT result =
                DefSubclassProc(hwnd, message, w_param, l_param);
            RedrawWindow(
                hwnd, nullptr, nullptr,
                RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
            return result;
        }
        case WM_NCDESTROY:
            RemovePropW(hwnd, L"ButtonHover");
            RemoveWindowSubclass(
                hwnd, StableActionButtonProc, subclass_id);
            break;
    }
    return DefSubclassProc(hwnd, message, w_param, l_param);
}

void InstallStableActionButtons(HWND hwnd) noexcept {
    for (const int control_id : {
             IDC_BUTTON_SHORTHAND_TABLE,
             IDC_BUTTON_DIRECT_APPS,
             IDC_BUTTON_APP_PROFILES,
             IDC_BUTTON_FUZZY_INPUT_CONFIG}) {
        if (HWND button = GetDlgItem(hwnd, control_id)) {
            // A themed Win32 paint pass can race the owner-draw transaction
            // during hover and temporarily replace the top border. Disable
            // theming for these controls and make their own paint handler the
            // single owner of every client repaint.
            SetWindowTheme(button, L"", L"");
            SetWindowSubclass(
                button, StableActionButtonProc,
                kStableActionButtonSubclassId, 0);
        }
    }
}

void PaintAccentToggleButton(HWND hwnd, HDC dc) noexcept {
    RECT rect{};
    GetClientRect(hwnd, &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) {
        return;
    }

    HDC mem_dc = CreateCompatibleDC(dc);
    HBITMAP mem_bmp = CreateCompatibleBitmap(dc, width, height);
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    const bool hovered = GetPropW(hwnd, L"ButtonHover") != nullptr;
    PaintAccentButton(
        hwnd, mem_dc, rect,
        SendMessageW(hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED,
        (SendMessageW(hwnd, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0,
        IsWindowEnabled(hwnd) != FALSE,
        GetFocus() == hwnd,
        hovered);

    BitBlt(dc, 0, 0, width, height, mem_dc, 0, 0, SRCCOPY);

    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
}

LRESULT CALLBACK AccentToggleButtonProc(
    HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param,
    UINT_PTR subclass_id, DWORD_PTR) {
    switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            PaintAccentToggleButton(hwnd, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT: {
            PaintAccentToggleButton(
                hwnd, reinterpret_cast<HDC>(w_param));
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (IsWindowEnabled(hwnd) && !GetPropW(hwnd, L"ButtonHover")) {
                SetPropW(hwnd, L"ButtonHover", reinterpret_cast<HANDLE>(1));
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case WM_MOUSELEAVE: {
            if (GetPropW(hwnd, L"ButtonHover")) {
                RemovePropW(hwnd, L"ButtonHover");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case BM_SETCHECK: {
            const LRESULT result =
                DefSubclassProc(hwnd, message, w_param, l_param);
            InvalidateRect(hwnd, nullptr, FALSE);
            return result;
        }
        case WM_ENABLE: {
            if (!w_param && GetPropW(hwnd, L"ButtonHover")) {
                RemovePropW(hwnd, L"ButtonHover");
            }
            const LRESULT result =
                DefSubclassProc(hwnd, message, w_param, l_param);
            InvalidateRect(hwnd, nullptr, FALSE);
            return result;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP: {
            const LRESULT result =
                DefSubclassProc(hwnd, message, w_param, l_param);
            InvalidateRect(hwnd, nullptr, FALSE);
            return result;
        }
        case WM_NCDESTROY:
            RemovePropW(hwnd, L"ButtonHover");
            RemoveWindowSubclass(hwnd, AccentToggleButtonProc, subclass_id);
            break;
    }
    return DefSubclassProc(hwnd, message, w_param, l_param);
}

void InstallAccentToggleButtons(HWND hwnd) noexcept {
    for (const int control_id : {
             IDC_RADIO_TELEX,
             IDC_RADIO_SIMPLE_TELEX,
             IDC_RADIO_VNI,
             IDC_RADIO_HOTKEY_CTRL_SHIFT,
             IDC_RADIO_HOTKEY_ALT_Z}) {
        if (HWND button = GetDlgItem(hwnd, control_id)) {
            SetWindowSubclass(
                button, AccentToggleButtonProc,
                kAccentToggleSubclassId, 0);
        }
    }
}

BOOL CALLBACK ApplyModernChildStyle(HWND child, LPARAM) {
    if (g_uiFont) {
        SendMessageW(
            child, WM_SETFONT, reinterpret_cast<WPARAM>(g_uiFont), TRUE);
    }

    wchar_t class_name[64]{};
    GetClassNameW(child, class_name, ARRAYSIZE(class_name));
    const bool is_button = _wcsicmp(class_name, L"Button") == 0;
    const bool is_combo_box = _wcsicmp(class_name, L"ComboBox") == 0;
    const bool is_rich_edit =
        _wcsicmp(class_name, MSFTEDIT_CLASS) == 0 ||
        _wcsicmp(class_name, L"RichEdit20W") == 0;
    const bool is_stable_action_button =
        is_button && IsStableActionButtonId(GetDlgCtrlID(child));
    const wchar_t* theme_name = g_uiDarkMode && !g_uiHighContrast
        ? (is_combo_box ? L"DarkMode_CFD" : L"DarkMode_Explorer")
        : L"Explorer";
    if (is_stable_action_button) {
        // Keep the custom painter as the sole owner after every theme refresh.
        // Re-enabling Explorer here reintroduced the one-pixel hover clipping.
        SetWindowTheme(child, L"", L"");
    } else if (is_button ||
        is_combo_box ||
        _wcsicmp(class_name, L"Edit") == 0 ||
        is_rich_edit ||
        _wcsicmp(class_name, WC_LISTVIEWW) == 0 ||
        _wcsicmp(class_name, L"Static") == 0) {
        SetWindowTheme(child, theme_name, nullptr);
    }

    if (_wcsicmp(class_name, WC_LISTVIEWW) == 0) {
        const UiPalette& palette = CurrentUiPalette();
        ListView_SetBkColor(child, palette.surface);
        ListView_SetTextBkColor(child, palette.surface);
        ListView_SetTextColor(child, palette.text);
    }
    return TRUE;
}

void ApplyDwmWindowStyle(HWND hwnd, bool main_window) noexcept {
    const BOOL dark_mode = g_uiDarkMode && !g_uiHighContrast;
    DwmSetWindowAttribute(
        hwnd, static_cast<DWMWINDOWATTRIBUTE>(kDwmUseImmersiveDarkMode),
        &dark_mode, sizeof(dark_mode));

    const DWORD corner_preference = kDwmCornerRound;
    DwmSetWindowAttribute(
        hwnd, static_cast<DWMWINDOWATTRIBUTE>(kDwmWindowCornerPreference),
        &corner_preference, sizeof(corner_preference));

    const bool transparency_enabled =
        ReadPersonalizeDword(L"EnableTransparency", 1) != 0;
    const DWORD backdrop = g_uiHighContrast || !transparency_enabled
        ? kDwmBackdropNone
        : (main_window
               ? kDwmBackdropMainWindow
               : kDwmBackdropTransientWindow);
    DwmSetWindowAttribute(
        hwnd, static_cast<DWMWINDOWATTRIBUTE>(kDwmSystemBackdropType),
        &backdrop, sizeof(backdrop));
}

void RefreshModernDialogStyle(HWND hwnd, bool main_window) noexcept {
    if (g_uiStyleRefreshInProgress) {
        return;
    }
    g_uiStyleRefreshInProgress = true;

    EnsureModernUiResources(hwnd);
    g_uiHighContrast = IsHighContrastEnabled();
    g_uiDarkMode = !g_uiHighContrast &&
        ReadPersonalizeDword(L"AppsUseLightTheme", 1) == 0;

    ApplyDwmWindowStyle(hwnd, main_window);
    SetWindowTheme(
        hwnd,
        g_uiDarkMode && !g_uiHighContrast
            ? L"DarkMode_Explorer"
            : L"Explorer",
        nullptr);
    EnumChildWindows(hwnd, ApplyModernChildStyle, 0);

    constexpr std::array<int, 9> kSectionIds{
        IDC_GROUP_METHOD,
        IDC_GROUP_OPTIONS,
        IDC_STATIC_CORRECTION_COLUMN,
        IDC_STATIC_PROTECTION_COLUMN,
        IDC_GROUP_UTILITIES,
        IDC_GROUP_APP_PROFILES,
        IDC_GROUP_HOTKEY,
        IDC_STATIC_STARTUP_SECTION,
        IDC_STATIC_SHORTHAND_RULES_LABEL,
    };
    for (const int control_id : kSectionIds) {
        if (HWND control = GetDlgItem(hwnd, control_id); control && g_sectionFont) {
            SendMessageW(
                control, WM_SETFONT,
                reinterpret_cast<WPARAM>(g_sectionFont), TRUE);
        }
    }
    for (const int control_id : {
             IDC_STATIC_STARTUP_DESC,
             IDC_STATIC_VERSION,
             IDC_STATIC_FUZZY_INPUT_STATUS,
             IDC_STATIC_FUZZY_INPUT_DESC}) {
        if (HWND control = GetDlgItem(hwnd, control_id);
            control && g_supportingFont) {
            SendMessageW(
                control, WM_SETFONT,
                reinterpret_cast<WPARAM>(g_supportingFont), TRUE);
        }
    }

    RedrawWindow(
        hwnd, nullptr, nullptr,
        RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);

    g_uiStyleRefreshInProgress = false;
}

void PaintModernDialogBackground(HWND hwnd, HDC dc, bool main_window) noexcept {
    RECT client_rect{};
    GetClientRect(hwnd, &client_rect);
    FillRect(dc, &client_rect, CurrentBackgroundBrush());

    DrawDialogSurfaceMarkers(hwnd, dc);

    if (!main_window) {
        return;
    }
    if (HWND separator = GetDlgItem(hwnd, IDC_STATIC_FOOTER_SEPARATOR)) {
        RECT footer_rect{};
        GetWindowRect(separator, &footer_rect);
        MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&footer_rect), 2);
        footer_rect.left = client_rect.left;
        footer_rect.right = client_rect.right;
        footer_rect.bottom = client_rect.bottom;
        FillRect(dc, &footer_rect, CurrentSurfaceBrush());
    }
}

bool IsSurfaceStaticControl(int control_id) noexcept {
    switch (control_id) {
        case IDC_GROUP_METHOD:
        case IDC_GROUP_OPTIONS:
        case IDC_STATIC_CORRECTION_COLUMN:
        case IDC_STATIC_PROTECTION_COLUMN:
        case IDC_STATIC_CORRECTION_LEVEL:
        case IDC_STATIC_ENGLISH_PROTECTION:
        case IDC_STATIC_FUZZY_INPUT_STATUS:
        case IDC_GROUP_UTILITIES:
        case IDC_STATIC_DIRECT_APPS:
        case IDC_GROUP_APP_PROFILES:
        case IDC_GROUP_HOTKEY:
        case IDC_STATIC_HOTKEY_MODE:
        case IDC_STATIC_STARTUP_SECTION:
        case IDC_STATIC_AUTO_START_MODE:
        case IDC_GROUP_LANGUAGE:
        case IDC_STATIC_KEYBOARD_LAYOUT:
        case IDC_STATIC_STARTUP_DESC:
        case IDC_STATIC_FOOTER_SEPARATOR:
        case IDC_STATIC_VERSION:
        case IDC_CHECK_SMART_UNDO:
        case IDC_CHECK_AUTO_WORD_SEGMENTATION:
        case IDC_CHECK_AUTO_CAPITALIZE:
        case IDC_CHECK_SMART_CONTEXT_PROTECTION:
        case IDC_CHECK_ENABLE_FUZZY_INPUT:
        case IDC_CHECK_ENABLE_SHORTHAND:
        case IDC_CHECK_ENABLE_LOG:
        case IDC_CHECK_ENABLE_APP_PROFILES:
        case IDC_CHECK_AUTO_APP_PROFILES:
            return true;
        default:
            return false;
    }
}

bool TryHandleModernDialogMessage(
    HWND hwnd,
    UINT message,
    WPARAM w_param,
    LPARAM l_param,
    bool main_window,
    INT_PTR& result) noexcept {
    EnsureModernUiResources(hwnd);
    switch (message) {
        case WM_DRAWITEM:
            if (DrawStableActionButton(
                    reinterpret_cast<const DRAWITEMSTRUCT*>(l_param))) {
                result = TRUE;
                return true;
            }
            return false;
        case WM_ERASEBKGND:
        case WM_PRINTCLIENT:
            PaintModernDialogBackground(
                hwnd, reinterpret_cast<HDC>(w_param), main_window);
            result = TRUE;
            return true;
        case WM_CTLCOLORDLG:
            result = reinterpret_cast<INT_PTR>(CurrentBackgroundBrush());
            return true;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            HDC dc = reinterpret_cast<HDC>(w_param);
            const HWND control = reinterpret_cast<HWND>(l_param);
            const int control_id = control ? GetDlgCtrlID(control) : 0;
            const UiPalette& palette = CurrentUiPalette();
            COLORREF text_color = palette.text;
            if (control_id == IDC_STATIC_STARTUP_DESC ||
                control_id == IDC_STATIC_VERSION ||
                control_id == IDC_STATIC_FUZZY_INPUT_STATUS ||
                control_id == IDC_STATIC_FUZZY_INPUT_DESC) {
                text_color = palette.secondary_text;
            } else if (control_id == IDC_CHECK_ENABLE_LOG) {
                text_color = palette.warning_text;
            } else if (control && !IsWindowEnabled(control)) {
                text_color = palette.disabled_text;
            }
            const bool is_surface = main_window && IsSurfaceStaticControl(control_id);
            const COLORREF bg_color = is_surface ? palette.surface : palette.background;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(
                dc,
                g_uiHighContrast ? GetSysColor(COLOR_BTNTEXT) : text_color);
            SetBkColor(
                dc,
                g_uiHighContrast
                    ? GetSysColor(COLOR_WINDOW)
                    : bg_color);
            if (!g_uiHighContrast && message == WM_CTLCOLORSTATIC) {
                result = reinterpret_cast<INT_PTR>(
                    is_surface
                        ? CurrentSurfaceBrush()
                        : CurrentBackgroundBrush());
                return true;
            }
            if (!g_uiHighContrast && message == WM_CTLCOLORBTN) {
                result = reinterpret_cast<INT_PTR>(
                    GetStockObject(HOLLOW_BRUSH));
                return true;
            }
            const bool uses_input_surface =
                message == WM_CTLCOLOREDIT ||
                message == WM_CTLCOLORLISTBOX;
            const bool uses_surface = main_window && (control_id == IDC_STATIC_VERSION);
            result = reinterpret_cast<INT_PTR>(
                uses_input_surface
                    ? CurrentInputBrush()
                    : (uses_surface
                           ? CurrentSurfaceBrush()
                           : CurrentBackgroundBrush()));
            return true;
        }
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            RefreshModernDialogStyle(hwnd, main_window);
            if (GetDlgItem(hwnd, IDC_EDIT_SHORTHAND_RULES)) {
                PostMessageW(hwnd, kShorthandRecolorMessage, 0, 0);
            }
            result = TRUE;
            return true;
        default:
            return false;
    }
}

void ApplyShorthandEditorThemeAndSyntax(HWND hwnd) noexcept {
    HWND editor = GetDlgItem(hwnd, IDC_EDIT_SHORTHAND_RULES);
    if (!editor) {
        return;
    }

    const UiPalette& palette = CurrentUiPalette();
    SendMessageW(
        editor, EM_SETBKGNDCOLOR, 0,
        g_uiHighContrast ? GetSysColor(COLOR_WINDOW) : palette.input_surface);

    GETTEXTLENGTHEX length_options{};
    length_options.flags = GTL_NUMCHARS | GTL_PRECISE;
    length_options.codepage = 1200;
    const LRESULT text_length = SendMessageW(
        editor, EM_GETTEXTLENGTHEX,
        reinterpret_cast<WPARAM>(&length_options), 0);
    if (text_length < 0 || text_length > 1024 * 1024) {
        return;
    }

    std::wstring text(static_cast<size_t>(text_length) + 1, L'\0');
    GETTEXTEX text_options{};
    text_options.cb = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    text_options.flags = GT_DEFAULT;
    text_options.codepage = 1200;
    const LRESULT copied = SendMessageW(
        editor, EM_GETTEXTEX,
        reinterpret_cast<WPARAM>(&text_options),
        reinterpret_cast<LPARAM>(text.data()));
    text.resize(static_cast<size_t>((std::max)(LRESULT{0}, copied)));

    CHARRANGE saved_selection{};
    SendMessageW(
        editor, EM_EXGETSEL, 0,
        reinterpret_cast<LPARAM>(&saved_selection));
    POINT saved_scroll{};
    SendMessageW(
        editor, EM_GETSCROLLPOS, 0,
        reinterpret_cast<LPARAM>(&saved_scroll));
    const DWORD event_mask = static_cast<DWORD>(
        SendMessageW(editor, EM_GETEVENTMASK, 0, 0));

    SendMessageW(editor, WM_SETREDRAW, FALSE, 0);
    SendMessageW(editor, EM_SETEVENTMASK, 0, 0);

    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR;
    format.crTextColor = g_uiHighContrast
        ? GetSysColor(COLOR_WINDOWTEXT)
        : palette.text;
    SendMessageW(
        editor, EM_SETCHARFORMAT, SCF_ALL,
        reinterpret_cast<LPARAM>(&format));

    if (!g_uiHighContrast) {
        format.crTextColor = palette.accent_hover;
        for (const ShorthandTemplateTagSpan& span :
             FindShorthandTemplateTagSpans(text)) {
            CHARRANGE range{
                static_cast<LONG>(span.start),
                static_cast<LONG>(span.start + span.length)};
            SendMessageW(
                editor, EM_EXSETSEL, 0,
                reinterpret_cast<LPARAM>(&range));
            SendMessageW(
                editor, EM_SETCHARFORMAT, SCF_SELECTION,
                reinterpret_cast<LPARAM>(&format));
        }
    }

    SendMessageW(
        editor, EM_EXSETSEL, 0,
        reinterpret_cast<LPARAM>(&saved_selection));
    SendMessageW(
        editor, EM_SETSCROLLPOS, 0,
        reinterpret_cast<LPARAM>(&saved_scroll));
    SendMessageW(editor, EM_SETEVENTMASK, 0, event_mask);
    SendMessageW(editor, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(editor, nullptr, TRUE);
}

} // namespace

std::wstring ReadShorthandFile(const std::wstring& filePath) {
    std::wstring content;
    ReadUtf8TextFile(filePath, content);
    return content;
}

bool WriteShorthandFile(const std::wstring& filePath, const std::wstring& content) {
    return WriteUtf8TextFileAtomic(filePath, content);
}

bool IsMainDialogEnglish(HWND hwndDlg) noexcept;

bool SaveConfigWithFeedback(HWND owner, const IMEConfig& config) {
    IMEConfig saved = config;
    // Windows' own keyboard-switch shortcut lives outside Neokey's settings, so
    // the box is only worth storing once the shortcut has actually been
    // changed. If Windows refuses, the box goes back to where it was rather
    // than claiming a change that did not happen.
    const bool was_disabled =
        LoadConfigFromRegistry().disable_windows_layout_hotkey;
    if (saved.disable_windows_layout_hotkey != was_disabled &&
        !ApplyWindowsLayoutHotkeySetting(
            saved.disable_windows_layout_hotkey)) {
        saved.disable_windows_layout_hotkey = was_disabled;
        CheckDlgButton(owner, IDC_CHECK_DISABLE_WIN_LAYOUT_HOTKEY,
                       was_disabled ? BST_CHECKED : BST_UNCHECKED);
        MessageBoxW(
            owner,
            IsMainDialogEnglish(owner)
                ? L"Windows would not let its keyboard-switch shortcut be "
                  L"changed. Every other setting has been saved."
                : L"Windows không cho đổi phím tắt chuyển bàn phím của nó. "
                  L"Các thiết lập còn lại vẫn được lưu.",
            L"Neokey",
            MB_OK | MB_ICONWARNING);
    }
    const bool save_succeeded = SaveConfigToRegistry(saved, true);
    // A failed save can still have written some values. Either way, replies to
    // the text service must be read again, even when the revision did not move.
    g_trayConfigCache.Invalidate();
    if (save_succeeded) {
        return true;
    }
    MessageBoxW(
        owner,
        L"Không thể lưu đầy đủ cấu hình Neokey. Hãy kiểm tra quyền ghi Registry và thử lại.",
        L"Neokey",
        MB_OK | MB_ICONERROR);
    return false;
}

std::wstring GetDlgItemTextString(HWND hwndDlg, int controlId) {
    HWND hwndEdit = GetDlgItem(hwndDlg, controlId);
    int len = GetWindowTextLengthW(hwndEdit);
    if (len <= 0) {
        return L"";
    }

    std::wstring text;
    text.resize(static_cast<size_t>(len) + 1);
    SendMessageW(hwndEdit, WM_GETTEXT, static_cast<WPARAM>(text.size()), reinterpret_cast<LPARAM>(&text[0]));
    text.resize(wcslen(text.c_str()));
    return text;
}

// The version this copy was built as, from the VERSION file beside the
// executable - the same file the packaging script stamps and the installer
// ships. Read rather than compiled in, so that the number shown, the number
// compared against a release, and the number in the package cannot drift
// apart. Empty when there is no answer, which the release check treats as
// "offer nothing".
std::wstring GetInstalledReleaseVersion() {
    wchar_t modulePath[MAX_PATH] = {0};
    if (GetModuleFileNameW(nullptr, modulePath, MAX_PATH) == 0) {
        return L"";
    }

    std::wstring path(modulePath);
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring versionPath =
        (slash == std::wstring::npos ? L"" : path.substr(0, slash + 1)) +
        L"VERSION";

    std::wstring version;
    if (!ReadUtf8TextFile(versionPath, version)) {
        return L"";
    }

    const size_t first = version.find_first_not_of(L" \t\r\n");
    const size_t last = version.find_last_not_of(L" \t\r\n");
    if (first == std::wstring::npos || last == std::wstring::npos) {
        return L"";
    }
    return version.substr(first, last - first + 1);
}

std::wstring GetConfigAppVersionText() {
    const std::wstring version = GetInstalledReleaseVersion();
    return version.empty() ? L"Version: dev" : L"Version: " + version;
}

// Read once. The file cannot change under a running copy without the copy
// being replaced, and the tray icon is rebuilt on every Explorer restart and
// every settings change.
// Another Vietnamese input method running now (CompetingVietnameseImeName), or
// empty. Read by the tooltip, which says so for as long as it runs: the
// balloon is said once and can be missed - shown while the screen is locked,
// or held back by Focus Assist - and UniKey then went on breaking words with
// its own icon hidden and nothing on screen to say why.
std::wstring g_runningCompetingIme;

std::wstring GetTrayTooltip() {
    static const std::wstring tip =
        vn_ime::BuildTrayTooltip(GetInstalledReleaseVersion());
    if (g_runningCompetingIme.empty()) {
        return tip;
    }
    const bool vietnamese = LoadConfigFromRegistry().typing_mode == 0;
    return tip + L"\n" + g_runningCompetingIme +
           (vietnamese ? L" đang chạy cùng Neokey" : L" is running alongside Neokey");
}

// Said once, when free typing is switched on.
//
// Free typing has no spaces to tell it where a syllable ends, so it works the
// boundaries out - and at Advanced it will also try to repair the syllable
// still being written. That is a guess. It is a careful one, refused unless the
// syllable before it and the repair are a pair the corpus recorded, and over
// the pair corpus it broke nothing. But a typist who finds any guessing
// intrusive should be told plainly where the switch is, rather than left to
// discover that the correction level is what controls it.
// Free typing with Split joined words also on. Free typing keeps a joined run
// as one word while it is typed, and Space still splits it: the commit does
// not read free typing's "keep the spelling" flag for the splitter, since
// that flag is set on every joined run (see core/commit_transform.hpp). Free
// typing never turns the splitter on - it raises the level to Advanced, and
// the splitter needs Experimental and its own box - so this only arises when
// a typist has ticked both, and is said then. Short enough for a balloon.
const wchar_t* FreeTypingSplitsJoinedRunsNote(bool english) {
    return english
        ? L"Split joined words is on too, so Space still splits a joined run "
          L"into words: \"vieetjnam\" shows as việtnam and goes in as two. "
          L"Turn Split joined words off to keep joined runs as typed."
        : L"Tách từ dính cũng đang bật, nên khi bấm Space chữ gõ liền vẫn bị "
          L"tách: \"vieetjnam\" hiện việtnam nhưng ra hai từ. Muốn giữ nguyên "
          L"chữ gõ liền, hãy tắt Tách từ dính.";
}

void ShowFreeTypingNote(HWND hwndDlg, bool level_raised,
                        bool splits_joined_runs) {
    const bool english = IsMainDialogEnglish(hwndDlg);
    std::wstring text = english
        ? (level_raised
               ? L"Free typing is on, and the correction level has been raised "
                 L"to Advanced. Switching free typing off puts it back.\n\n"
               : L"Free typing is on.\n\n")
        : (level_raised
               ? L"Gõ tự do đã bật, và mức sửa lỗi được nâng lên Nâng cao. Tắt "
                 L"gõ tự do thì mức sửa lỗi trở lại như trước.\n\n"
               : L"Gõ tự do đã bật.\n\n");
    text += english
        ? L"Typing a name as one run - \"nguyenvanan\" - leaves Neokey to work "
          L"out where each syllable ends, and at Advanced it will also try to "
          L"repair the syllable you are still writing when a key slips onto a "
          L"neighbour: \"goijlag\" becomes \"gọilà\".\n\n"
          L"That is a guess. It is only made when the syllable before it and "
          L"the repair are a pair Neokey has on record, so it stays quiet "
          L"nearly always - but it can still be wrong.\n\n"
          L"If it gets in the way, set Correction level back to Normal. Free "
          L"typing keeps working; only the guessing stops."
        : L"Gõ liền cả tên - \"nguyenvanan\" - thì Neokey phải tự tìm ranh giới "
          L"từng âm tiết, và ở mức Nâng cao nó còn thử sửa âm tiết bạn đang gõ "
          L"dở khi tay trượt sang phím bên cạnh: \"goijlag\" thành \"gọilà\".\n\n"
          L"Đây là phỏng đoán. Neokey chỉ sửa khi âm tiết đứng trước và từ sửa "
          L"ra là một cặp có trong dữ liệu, nên hầu như nó nằm im - nhưng vẫn "
          L"có thể đoán sai.\n\n"
          L"Nếu thấy vướng, hãy đưa Mức sửa lỗi về Bình thường. Gõ tự do vẫn "
          L"chạy, chỉ phần phỏng đoán là tắt.";
    if (splits_joined_runs) {
        text += L"\n\n";
        text += FreeTypingSplitsJoinedRunsNote(english);
    }
    MessageBoxW(hwndDlg, text.c_str(),
                english ? L"Free typing - Neokey" : L"Gõ tự do - Neokey",
                MB_OK | MB_ICONINFORMATION);
}

void ShowCorrectionHelpDialog(HWND hwndDlg, int typingMode) {
    if (typingMode == 0) { // Vietnamese
        std::wstring text =
            L"BẢNG PHÂN CẤP TÍNH NĂNG TỰ ĐỘNG SỬA LỖI\n"
            L"=========================================\n\n"
            L"1. Tắt (Off):\n"
            L"   - Không tự động sửa bất kỳ từ nào.\n"
            L"   - Phím dấu gõ trước nguyên âm vẫn được nhận ở mọi mức\n"
            L"     (v6ay5 -> vậy, vwatj -> vặt): đó là cách gõ, không phải sửa lỗi.\n\n"
            L"2. Bình thường (Normal - Mặc định):\n"
            L"   - Tự đổi uo -> ươ / uô (dduocj -> được, muons -> muốn).\n"
            L"   - Thêm T cuối cho ie/uye khi gõ Telex (thuyes -> thuyết, vies -> viết).\n"
            L"   - Chuẩn hóa vị trí dấu thanh (hòa -> hoà).\n"
            L"   - Tự bù phím mũ/móc khi gõ nhầm dấu (kiẻm -> kiểm).\n"
            L"   - Sửa phím dấu gõ trượt sang phím bên cạnh (binhg -> bình,\n"
            L"     hoa75c -> hoặc).\n\n"
            L"3. Nâng cao (Advanced):\n"
            L"   - Bao gồm toàn bộ tính năng mức Bình thường.\n"
            L"   - Đảo 2 phụ âm đầu (hcao -> chao, gnon -> ngon, hpong -> phong).\n"
            L"   - Đảo 2 ký tự cuối (đườgn -> đường).\n"
            L"   - Tự bù phụ âm cuối bị thiếu (tuầ -> tuần).\n"
            L"   - Tự bù dấu thanh bị thiếu (thuyêt -> thuyết).\n\n"
            L"4. Thử nghiệm (Experimental):\n"
            L"   - Bao gồm toàn bộ tính năng mức Nâng cao.\n"
            L"   - Tự sửa từ gõ lộn xộn/sai 1-2 phím tổng quát (Damerau-Levenshtein).\n"
            L"   - Dùng TỪ ĐỨNG TRƯỚC để chọn khi một lỗi gõ có nhiều cách hiểu:\n"
            L"     gõ nhầm \"phood\" sau chữ \"thành\" ra \"phố\", vì \"thành phố\"\n"
            L"     là cụm có thật còn \"thành phổ\" thì không. Chỉ xét khi nhấn\n"
            L"     phím cách, và chỉ khi đúng một cách hiểu hợp với từ trước;\n"
            L"     không rõ thì Neokey giữ nguyên như bạn đã gõ.\n\n"
            L"GÕ SONG NGỮ VIỆT-ANH (độc lập):\n"
            L"   - Tắt: chỉ áp dụng quy tắc gõ tiếng Việt.\n"
            L"   - Cơ bản: dùng từ Anh phổ biến, ưu tiên chuỗi gõ Việt chuẩn.\n"
            L"   - Đa lĩnh vực: mở rộng toàn bộ từ vựng kỹ thuật, kinh tế, xã hội.\n\n"
            L"BẢO VỆ URL, EMAIL VÀ MÃ (độc lập):\n"
            L"   - Giữ nguyên URL, email và định danh mã rõ ràng.\n"
            L"   - Không thay các quy tắc VNI/Telex tiếng Việt chuẩn.\n\n"
            L"GÕ PHƯƠNG NGỮ (độc lập):\n"
            L"   - Chỉ áp dụng các nhóm phát âm người dùng tự chọn.\n"
            L"   - Kiểm tra từ hiện tại và bigram hai từ khi nhấn phím cách.\n"
            L"   - Nếu kết quả không duy nhất hoặc ngữ cảnh không khớp, Neokey giữ nguyên.\n\n"
            L"TỰ TÁCH TỪ KHI NHẤN PHÍM CÁCH:\n"
            L"   - Chỉ chạy ở mức Thử nghiệm và với cụm chắc chắn.";

        MessageBoxW(hwndDlg, text.c_str(), L"Thông tin Phân cấp Sửa lỗi - Neokey", MB_OK | MB_ICONINFORMATION);
    } else { // English
        std::wstring text =
            L"AUTO-CORRECTION FEATURE LEVELS\n"
            L"===============================\n\n"
            L"1. Off:\n"
            L"   - Disables all automatic corrections.\n"
            L"   - A mark key typed before its vowel is still accepted at every\n"
            L"     level (v6ay5 -> vậy, vwatj -> vặt): that is typing, not correction.\n\n"
            L"2. Normal (Default):\n"
            L"   - Converts uo -> ươ / uô (dduocj -> được, muons -> muốn).\n"
            L"   - Appends missing final T for ie/uye in Telex (thuyes -> thuyết, vies -> viết).\n"
            L"   - Standardizes tone mark placement (hòa -> hoà).\n"
            L"   - Fixes missing modifiers on accent typos (kiẻm -> kiểm).\n"
            L"   - Fixes a mark key slipped onto its neighbour (binhg -> bình,\n"
            L"     hoa75c -> hoặc).\n\n"
            L"3. Advanced:\n"
            L"   - Includes all Normal features.\n"
            L"   - Fixes swapped initial 2 consonants (hcao -> chao, gnon -> ngon, hpong -> phong).\n"
            L"   - Fixes swapped final 2 characters (đườgn -> đường).\n"
            L"   - Auto-completes missing final consonant (tuầ -> tuần).\n"
            L"   - Auto-completes missing tone mark (thuyêt -> thuyết).\n\n"
            L"4. Experimental:\n"
            L"   - Includes all Advanced features.\n"
            L"   - General Damerau-Levenshtein typo correction (1-2 key distance).\n"
            L"   - Uses the WORD BEFORE to choose when a typo has several readings:\n"
            L"     a slipped \"phood\" after \"thành\" becomes \"phố\", because\n"
            L"     \"thành phố\" is a recorded pair and \"thành phổ\" is not. Only on\n"
            L"     Space, and only when exactly one reading fits the previous word;\n"
            L"     anything less certain is left exactly as you typed it.\n\n"
            L"VIETNAMESE-ENGLISH BILINGUAL TYPING (independent):\n"
            L"   - Off: applies Vietnamese typing rules only.\n"
            L"   - Basic: uses common English words but favors canonical Vietnamese input.\n"
            L"   - Multi-domain: uses the complete extended technical, economic, and social lexicon.\n\n"
            L"URL, EMAIL, AND CODE PROTECTION (independent):\n"
            L"   - Preserves clear URLs, email addresses, and code identifiers.\n"
            L"   - Keeps canonical Vietnamese VNI/Telex rules active.\n\n"
            L"FUZZY INPUT (independent):\n"
            L"   - Applies only the regional pronunciation groups selected by the user.\n"
            L"   - Checks the current token and an exact two-token bigram on Space.\n"
            L"   - Keeps the text unchanged when the result is ambiguous or context does not match.\n\n"
            L"SPLIT JOINED WORDS ON SPACE:\n"
            L"   - Runs only at Experimental for high-confidence phrases.";

        MessageBoxW(hwndDlg, text.c_str(), L"Auto-Correction Info - Neokey", MB_OK | MB_ICONINFORMATION);
    }
}

void PopulateMainModeCombos(HWND hwndDlg, int typingMode) {
    HWND auto_start_combo = GetDlgItem(hwndDlg, IDC_COMBO_AUTO_START);
    if (auto_start_combo) {
        LRESULT selected = SendMessageW(
            auto_start_combo, CB_GETCURSEL, 0, 0);
        if (selected == CB_ERR) {
            selected = 0;
        }
        SendMessageW(auto_start_combo, CB_RESETCONTENT, 0, 0);
        SendMessageW(
            auto_start_combo, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(typingMode == 0 ? L"Không" : L"No"));
        SendMessageW(
            auto_start_combo, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(typingMode == 0 ? L"Có" : L"Yes"));
        SendMessageW(
            auto_start_combo, CB_SETCURSEL,
            static_cast<WPARAM>(selected), 0);
    }

    HWND language_combo = GetDlgItem(hwndDlg, IDC_COMBO_LANGUAGE);
    if (language_combo) {
        SendMessageW(language_combo, CB_RESETCONTENT, 0, 0);
        SendMessageW(
            language_combo, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(L"Tiếng Việt"));
        SendMessageW(
            language_combo, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(L"English"));
        SendMessageW(
            language_combo, CB_SETCURSEL,
            static_cast<WPARAM>(typingMode == 0 ? 0 : 1), 0);
    }

    // Each item carries its layout id; WM_INITDIALOG picks the user's.
    HWND keyboard_combo = GetDlgItem(hwndDlg, IDC_COMBO_KEYBOARD_LAYOUT);
    if (keyboard_combo) {
        const LRESULT selected =
            SendMessageW(keyboard_combo, CB_GETCURSEL, 0, 0);
        SendMessageW(keyboard_combo, CB_RESETCONTENT, 0, 0);
        for (const KeyboardLayoutChoice& choice : kKeyboardLayoutChoices) {
            const std::wstring name(typingMode == 0 ? choice.name_vi
                                                    : choice.name_en);
            const LRESULT index = SendMessageW(
                keyboard_combo, CB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(name.c_str()));
            if (index != CB_ERR && index != CB_ERRSPACE) {
                SendMessageW(keyboard_combo, CB_SETITEMDATA,
                             static_cast<WPARAM>(index),
                             static_cast<LPARAM>(choice.id));
            }
        }
        if (selected != CB_ERR) {
            SendMessageW(keyboard_combo, CB_SETCURSEL,
                         static_cast<WPARAM>(selected), 0);
        }
    }
}

void SelectKeyboardLayout(HWND hwndDlg, WORD id) {
    HWND combo = GetDlgItem(hwndDlg, IDC_COMBO_KEYBOARD_LAYOUT);
    const LRESULT count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (LRESULT index = 0; index < count; ++index) {
        if (SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(index),
                         0) == static_cast<LRESULT>(id)) {
            SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
            return;
        }
    }
}

WORD SelectedKeyboardLayout(HWND hwndDlg) {
    const LRESULT index = SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_KEYBOARD_LAYOUT, CB_GETCURSEL, 0, 0);
    if (index == CB_ERR) {
        return setup::CurrentKeyboardLayout();
    }
    return SanitizeKeyboardLayoutId(static_cast<DWORD>(SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_KEYBOARD_LAYOUT, CB_GETITEMDATA,
        static_cast<WPARAM>(index), 0)));
}

bool IsMainDialogEnglish(HWND hwndDlg) noexcept {
    return SendDlgItemMessageW(
               hwndDlg, IDC_COMBO_LANGUAGE, CB_GETCURSEL, 0, 0) == 1;
}

MainFuzzyInputState* GetMainFuzzyInputState(HWND hwndDlg) noexcept {
    return reinterpret_cast<MainFuzzyInputState*>(
        GetWindowLongPtrW(hwndDlg, GWLP_USERDATA));
}

int CountSelectedFuzzyInputOptions(DWORD flags) noexcept {
    flags = NormalizeFuzzyInputFlags(flags);
    int count = 0;
    while (flags != 0) {
        count += static_cast<int>(flags & 1u);
        flags >>= 1;
    }
    return count;
}

void UpdateFuzzyInputStatus(HWND hwndDlg) {
    const MainFuzzyInputState* state = GetMainFuzzyInputState(hwndDlg);
    const DWORD flags = state ? NormalizeFuzzyInputFlags(state->pending_flags) : 0;
    const bool enabled =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT) ==
            BST_CHECKED &&
        flags != 0;
    std::wstring status;
    if (!enabled) {
        status = IsMainDialogEnglish(hwndDlg) ? L"Off" : L"Đang tắt";
    } else {
        const int count = CountSelectedFuzzyInputOptions(flags);
        status = IsMainDialogEnglish(hwndDlg)
            ? L"Selected: " + std::to_wstring(count)
            : L"Đã chọn: " + std::to_wstring(count);
    }
    SetDlgItemTextW(
        hwndDlg, IDC_STATIC_FUZZY_INPUT_STATUS, status.c_str());
}

// Defined below, beside the page tables it walks. Called from here so the
// feature column is translated on every path that translates the rest, not
// only at startup.
void SetConfigNavLabels(HWND hwndDlg, bool vietnamese);

void TranslateDialog(HWND hwndDlg, int typingMode) {
    SetConfigNavLabels(hwndDlg, typingMode == 0);
    if (typingMode == 0) { // Vietnamese
        SetWindowTextW(hwndDlg, L"Cấu hình Neokey");
        SetDlgItemTextW(hwndDlg, IDC_GROUP_METHOD, L"Kiểu gõ");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_TELEX, L"Telex");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_SIMPLE_TELEX, L"Telex đơn giản");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_VNI, L"VNI");
        
        SetDlgItemTextW(hwndDlg, IDC_GROUP_OPTIONS, L"Sửa lỗi và gõ song ngữ");
        SetDlgItemTextW(hwndDlg, IDC_GROUP_UTILITIES, L"Tiện ích");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_CORRECTION_COLUMN, L"Gõ tiếng Việt");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_PROTECTION_COLUMN, L"Gõ song ngữ Việt-Anh");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_CORRECTION_LEVEL, L"Mức:");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_CORRECTION_HELP, L"?");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_ENGLISH_PROTECTION, L"Chế độ:");
        
        HWND hwndCombo = GetDlgItem(hwndDlg, IDC_COMBO_CORRECTION_LEVEL);
        LRESULT curSel = SendMessageW(hwndCombo, CB_GETCURSEL, 0, 0);
        if (curSel == CB_ERR) curSel = 1;
        SendMessageW(hwndCombo, CB_RESETCONTENT, 0, 0);
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Tắt"));
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Bình thường"));
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Nâng cao"));
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Thử nghiệm"));
        SendMessageW(hwndCombo, CB_SETCURSEL, static_cast<WPARAM>(curSel), 0);

        HWND hwndEnglishCombo = GetDlgItem(hwndDlg, IDC_COMBO_ENGLISH_PROTECTION);
        LRESULT englishSel = SendMessageW(hwndEnglishCombo, CB_GETCURSEL, 0, 0);
        if (englishSel == CB_ERR) englishSel = 1;
        SendMessageW(hwndEnglishCombo, CB_RESETCONTENT, 0, 0);
        SendMessageW(hwndEnglishCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Tắt"));
        SendMessageW(hwndEnglishCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Cơ bản"));
        SendMessageW(hwndEnglishCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Đa lĩnh vực"));
        SendMessageW(hwndEnglishCombo, CB_SETCURSEL, static_cast<WPARAM>(englishSel), 0);
        
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_LOG, L"Ghi log gỡ lỗi (debug)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_SHORTHAND, L"Bật tính năng gõ tắt");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_SMART_CONTEXT_PROTECTION, L"Bảo vệ URL, email và mã");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT, L"Bật gõ phương ngữ");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_FUZZY_INPUT_CONFIG, L"Cấu hình...");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_SMART_UNDO, L"Backspace hoàn tác sửa/gõ tắt");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION, L"Tách từ dính (Thử nghiệm)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_SYNTHETIC_FALLBACK,
                        L"Thử đổi cách gõ khi ứng dụng hiện ô nhập nhỏ");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_SHORTHAND_TABLE, L"Bảng gõ tắt...");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_CAPITALIZE, L"Tự viết hoa sau dấu chấm");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_VNI_NUMPAD,
                        L"Gõ dấu VNI bằng bàn phím số");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_NEW_STYLE_TONE,
                        L"Đặt dấu kiểu mới (hoà, khoẻ, thuỷ)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_QUICK_TELEX,
                        L"Gõ nhanh phụ âm đầu (tt=th, nn=ng, cc=ch)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENGLISH_RESTORE_HOTKEY,
                        L"Alt+Backspace trả chữ vừa gõ về tiếng Anh");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_STRIP_MARKS_ON_BACKSPACE,
                        L"Backspace ở từ gõ sai bỏ dấu, về chữ gốc (Thử nghiệm)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FREE_TYPING, L"Gõ tự do (tên ghép)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_UNDERSCORE_SEPARATOR, L"Dấu _ ngắt từ như khoảng trắng");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_KEYBOARD_LAYOUT, L"Bàn phím:");
        SetDlgItemTextW(hwndDlg, IDC_GROUP_APP_PROFILES, L"Thiết lập theo ứng dụng");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_APP_PROFILES, L"Dùng kiểu gõ riêng cho từng ứng dụng");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_APP_PROFILES, L"Tự nhớ kiểu gõ/trạng thái tắt");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_APP_PROFILES, L"Ứng dụng...");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_DIRECT_APPS, L"Chế độ Direct inline/commit");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_DIRECT_APPS, L"Cấu hình...");
        
        SetDlgItemTextW(hwndDlg, IDC_GROUP_HOTKEY, L"Phím tắt");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_HOTKEY_MODE, L"Bật hoặc tắt Neokey");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_HOTKEY_CTRL_SHIFT, L"Ctrl + Shift");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_HOTKEY_ALT_Z, L"Alt + Z");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_DISABLE_WIN_LAYOUT_HOTKEY,
                        L"Tắt phím đổi bàn phím của Windows (Ctrl+Shift, Alt+Shift)");

        SetDlgItemTextW(hwndDlg, IDC_GROUP_LANGUAGE, L"Ngôn ngữ:");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_STARTUP_SECTION, L"Khởi động");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_AUTO_START_MODE, L"Khởi động cùng Windows");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_SIGN_IN_SCREEN, L"Dùng Neokey ở màn hình đăng nhập và khóa máy");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_STARTUP_DESC, L"Bộ gõ hoạt động độc lập.");
        PopulateMainModeCombos(hwndDlg, typingMode);
        
        wchar_t verText[128];
        GetDlgItemTextW(hwndDlg, IDC_STATIC_VERSION, verText, 128);
        std::wstring sVer(verText);
        if (sVer.find(L"Version:") != std::wstring::npos) {
            sVer.replace(sVer.find(L"Version:"), 8, L"Phiên bản:");
            SetDlgItemTextW(hwndDlg, IDC_STATIC_VERSION, sVer.c_str());
        }
        
        SetDlgItemTextW(hwndDlg, IDOK, L"OK");
        SetDlgItemTextW(hwndDlg, IDCANCEL, L"Hủy bỏ");
        SetDlgItemTextW(hwndDlg, IDAPPLY, L"Áp dụng");
    } else { // English
        SetWindowTextW(hwndDlg, L"Neokey Configuration");
        SetDlgItemTextW(hwndDlg, IDC_GROUP_METHOD, L"Typing method");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_TELEX, L"Telex");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_SIMPLE_TELEX, L"Simple Telex");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_VNI, L"VNI");
        
        SetDlgItemTextW(hwndDlg, IDC_GROUP_OPTIONS, L"Correction and bilingual typing");
        SetDlgItemTextW(hwndDlg, IDC_GROUP_UTILITIES, L"Utilities");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_CORRECTION_COLUMN, L"Vietnamese typing");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_PROTECTION_COLUMN, L"Vietnamese-English typing");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_CORRECTION_LEVEL, L"Level:");
        
        HWND hwndCombo = GetDlgItem(hwndDlg, IDC_COMBO_CORRECTION_LEVEL);
        LRESULT curSel = SendMessageW(hwndCombo, CB_GETCURSEL, 0, 0);
        if (curSel == CB_ERR) curSel = 1;
        SendMessageW(hwndCombo, CB_RESETCONTENT, 0, 0);
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Off"));
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Normal"));
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Advanced"));
        SendMessageW(hwndCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Experimental"));
        SendMessageW(hwndCombo, CB_SETCURSEL, static_cast<WPARAM>(curSel), 0);
        
        SetDlgItemTextW(hwndDlg, IDC_STATIC_ENGLISH_PROTECTION, L"Mode:");
        HWND hwndEnglishCombo = GetDlgItem(hwndDlg, IDC_COMBO_ENGLISH_PROTECTION);
        LRESULT englishSel = SendMessageW(hwndEnglishCombo, CB_GETCURSEL, 0, 0);
        if (englishSel == CB_ERR) englishSel = 1;
        SendMessageW(hwndEnglishCombo, CB_RESETCONTENT, 0, 0);
        SendMessageW(hwndEnglishCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Off"));
        SendMessageW(hwndEnglishCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Basic"));
        SendMessageW(hwndEnglishCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Multi-domain"));
        SendMessageW(hwndEnglishCombo, CB_SETCURSEL, static_cast<WPARAM>(englishSel), 0);
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_LOG, L"Debug log");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_SHORTHAND, L"Enable shorthand");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_SMART_CONTEXT_PROTECTION, L"Protect URL, email, and code");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT, L"Enable fuzzy input");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_FUZZY_INPUT_CONFIG, L"Configure...");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_SMART_UNDO, L"Backspace undoes correction/shorthand");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION, L"Split joined words (Experimental)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_SYNTHETIC_FALLBACK,
                        L"Try another typing mode when an app shows a floating input box");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_SHORTHAND_TABLE, L"Shorthand table...");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_CAPITALIZE, L"Auto-capitalize after period");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_VNI_NUMPAD,
                        L"VNI tones on the numeric keypad");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_NEW_STYLE_TONE,
                        L"New-style tone marks (hoà, khoẻ, thuỷ)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_QUICK_TELEX,
                        L"Quick Telex (tt=th, nn=ng, cc=ch)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENGLISH_RESTORE_HOTKEY,
                        L"Alt+Backspace turns the word back into English");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_STRIP_MARKS_ON_BACKSPACE,
                        L"Backspace in a mistyped word drops its marks (Experimental)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FREE_TYPING, L"Free typing (joined names)");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_UNDERSCORE_SEPARATOR, L"Underscore separates words");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_KEYBOARD_LAYOUT, L"Keyboard:");
        SetDlgItemTextW(hwndDlg, IDC_GROUP_APP_PROFILES, L"Per-app typing modes");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_ENABLE_APP_PROFILES, L"Use per-app typing settings");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_AUTO_APP_PROFILES, L"Remember mode per app");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_APP_PROFILES, L"Configure apps...");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_DIRECT_APPS, L"Direct inline/commit modes");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_DIRECT_APPS, L"Configure...");
        
        SetDlgItemTextW(hwndDlg, IDC_GROUP_HOTKEY, L"Hotkey");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_HOTKEY_MODE, L"Turn Neokey on/off");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_HOTKEY_CTRL_SHIFT, L"Ctrl + Shift");
        SetDlgItemTextW(hwndDlg, IDC_RADIO_HOTKEY_ALT_Z, L"Alt + Z");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_DISABLE_WIN_LAYOUT_HOTKEY,
                        L"Turn off Windows' keyboard-switch shortcut (Ctrl+Shift, Alt+Shift)");

        SetDlgItemTextW(hwndDlg, IDC_GROUP_LANGUAGE, L"Language:");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_STARTUP_SECTION, L"Startup");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_AUTO_START_MODE, L"Start with Windows");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_SIGN_IN_SCREEN, L"Use Neokey on the sign-in and lock screen");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_STARTUP_DESC, L"IME runs independently.");
        PopulateMainModeCombos(hwndDlg, typingMode);
        
        wchar_t verText[128];
        GetDlgItemTextW(hwndDlg, IDC_STATIC_VERSION, verText, 128);
        std::wstring sVer(verText);
        if (sVer.find(L"Phiên bản:") != std::wstring::npos) {
            sVer.replace(sVer.find(L"Phiên bản:"), 10, L"Version:");
            SetDlgItemTextW(hwndDlg, IDC_STATIC_VERSION, sVer.c_str());
        }
        
        SetDlgItemTextW(hwndDlg, IDOK, L"OK");
        SetDlgItemTextW(hwndDlg, IDCANCEL, L"Cancel");
        SetDlgItemTextW(hwndDlg, IDAPPLY, L"Apply");
    }
    UpdateFuzzyInputStatus(hwndDlg);
}

// The settings window's copy of IMEConfig::correction_level_before_free_typing:
// set when ticking free typing raises the level box, put back into the box
// when it is unticked, and forgotten when the level is chosen by hand.
std::optional<CorrectionLevel> g_dialogLevelBeforeFreeTyping;

IMEConfig ReadConfigFromDialog(HWND hwndDlg) {
    IMEConfig config = LoadConfigFromRegistry();
    if (IsDlgButtonChecked(hwndDlg, IDC_RADIO_TELEX) == BST_CHECKED) {
        config.input_method = core::InputMethod::Telex;
    } else if (IsDlgButtonChecked(hwndDlg, IDC_RADIO_SIMPLE_TELEX) == BST_CHECKED) {
        config.input_method = core::InputMethod::SimpleTelex;
    } else if (IsDlgButtonChecked(hwndDlg, IDC_RADIO_VNI) == BST_CHECKED) {
        config.input_method = core::InputMethod::VNI;
    }
    LRESULT index = SendDlgItemMessageW(hwndDlg, IDC_COMBO_CORRECTION_LEVEL, CB_GETCURSEL, 0, 0);
    if (index == CB_ERR) {
        config.auto_correct_level = CorrectionLevel::Normal;
    } else {
        config.auto_correct_level = NormalizeCorrectionLevelValue(static_cast<DWORD>(index));
    }
    config.enable_auto_correct = (config.auto_correct_level != CorrectionLevel::Off);
    LRESULT englishIndex = SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_ENGLISH_PROTECTION, CB_GETCURSEL, 0, 0);
    config.english_protection_level = englishIndex == CB_ERR
        ? EnglishProtectionLevel::Balanced
        : NormalizeEnglishProtectionLevelValue(static_cast<DWORD>(englishIndex));
    config.enable_log = (IsDlgButtonChecked(hwndDlg, IDC_CHECK_ENABLE_LOG) == BST_CHECKED);
    config.enable_shorthand = (IsDlgButtonChecked(hwndDlg, IDC_CHECK_ENABLE_SHORTHAND) == BST_CHECKED);
    config.enable_smart_undo =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_SMART_UNDO) == BST_CHECKED;
    config.enable_smart_context_protection =
        IsDlgButtonChecked(
            hwndDlg, IDC_CHECK_SMART_CONTEXT_PROTECTION) == BST_CHECKED;
    if (const MainFuzzyInputState* fuzzy_state =
            GetMainFuzzyInputState(hwndDlg)) {
        config.fuzzy_input_flags =
            NormalizeFuzzyInputFlags(fuzzy_state->pending_flags);
    }
    config.enable_fuzzy_input = IsFuzzyInputEffectivelyEnabled(
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT) ==
            BST_CHECKED,
        config.fuzzy_input_flags);
    config.enable_auto_synthetic_fallback =
        IsDlgButtonChecked(
            hwndDlg, IDC_CHECK_AUTO_SYNTHETIC_FALLBACK) == BST_CHECKED;
    config.enable_vni_numpad =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_VNI_NUMPAD) == BST_CHECKED;
    config.new_style_tone_placement =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_NEW_STYLE_TONE) == BST_CHECKED;
    config.enable_quick_telex =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_QUICK_TELEX) == BST_CHECKED;
    config.enable_english_restore_hotkey =
        IsDlgButtonChecked(
            hwndDlg, IDC_CHECK_ENGLISH_RESTORE_HOTKEY) == BST_CHECKED;
    config.strip_marks_on_backspace =
        IsDlgButtonChecked(
            hwndDlg, IDC_CHECK_STRIP_MARKS_ON_BACKSPACE) == BST_CHECKED;
    config.disable_windows_layout_hotkey =
        IsDlgButtonChecked(
            hwndDlg, IDC_CHECK_DISABLE_WIN_LAYOUT_HOTKEY) == BST_CHECKED;
    config.enable_auto_word_segmentation =
        NormalizeAutoWordSegmentationEnabled(
            IsDlgButtonChecked(
                hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION) == BST_CHECKED,
            config.auto_correct_level);
    config.enable_auto_capitalize = (IsDlgButtonChecked(hwndDlg, IDC_CHECK_AUTO_CAPITALIZE) == BST_CHECKED);
    config.enable_free_typing =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_FREE_TYPING) == BST_CHECKED;
    config.correction_level_before_free_typing =
        config.enable_free_typing ? g_dialogLevelBeforeFreeTyping
                                  : std::nullopt;
    config.underscore_as_separator =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_UNDERSCORE_SEPARATOR) == BST_CHECKED;
    config.enable_app_input_profiles =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_ENABLE_APP_PROFILES) ==
        BST_CHECKED;
    config.enable_auto_app_input_profiles =
        IsDlgButtonChecked(hwndDlg, IDC_CHECK_AUTO_APP_PROFILES) ==
        BST_CHECKED;
    config.enable_auto_start = SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_AUTO_START, CB_GETCURSEL, 0, 0) == 1;
    
    if (IsDlgButtonChecked(hwndDlg, IDC_RADIO_HOTKEY_CTRL_SHIFT) == BST_CHECKED) {
        config.hotkey_mode = 0;
    } else if (IsDlgButtonChecked(hwndDlg, IDC_RADIO_HOTKEY_ALT_Z) == BST_CHECKED) {
        config.hotkey_mode = 1;
    }

    config.typing_mode = IsMainDialogEnglish(hwndDlg) ? 1 : 0;
    
    return config;
}

INT_PTR CALLBACK ShorthandDialogProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    INT_PTR modern_result = FALSE;
    if (TryHandleModernDialogMessage(
            hwndDlg, uMsg, wParam, lParam, false, modern_result)) {
        return modern_result;
    }
    switch (uMsg) {
        case WM_INITDIALOG: {
            HideSurfaceLayoutMarkers(hwndDlg);
            // Set text limit of the multiline edit to 16MB
            SendDlgItemMessage(hwndDlg, IDC_EDIT_SHORTHAND_RULES, EM_SETLIMITTEXT, 16 * 1024 * 1024, 0);

            // Load shorthand rules
            std::wstring filePath = GetShorthandFilePath(nullptr);
            std::wstring content = ReadShorthandFile(filePath);
            SetDlgItemTextW(hwndDlg, IDC_EDIT_SHORTHAND_RULES, content.c_str());

            // Translate dialog UI based on config.typing_mode
            IMEConfig config = LoadConfigFromRegistry();
            SetWindowLongPtrW(hwndDlg, DWLP_USER, config.typing_mode);
            if (config.typing_mode == 0) { // VIE
                SetWindowTextW(hwndDlg, L"Bảng Từ Gõ Tắt");
                SetDlgItemTextW(hwndDlg, IDC_STATIC_SHORTHAND_RULES_LABEL, L"Quy tắc của bạn");
                SetDlgItemTextW(hwndDlg, IDC_BUTTON_IMPORT, L"Nhập file...");
                SetDlgItemTextW(hwndDlg, IDC_BUTTON_EXPORT, L"Xuất file...");
                SetDlgItemTextW(hwndDlg, IDC_BUTTON_SHORTHAND_GUIDE, L"Hướng dẫn...");
                SetDlgItemTextW(hwndDlg, IDOK, L"Lưu");
                SetDlgItemTextW(hwndDlg, IDCANCEL, L"Hủy bỏ");
            } else { // ENG
                SetWindowTextW(hwndDlg, L"Shorthand Rules");
                SetDlgItemTextW(hwndDlg, IDC_STATIC_SHORTHAND_RULES_LABEL, L"Your rules");
                SetDlgItemTextW(hwndDlg, IDC_BUTTON_IMPORT, L"Import...");
                SetDlgItemTextW(hwndDlg, IDC_BUTTON_EXPORT, L"Export...");
                SetDlgItemTextW(hwndDlg, IDC_BUTTON_SHORTHAND_GUIDE, L"Guide...");
                SetDlgItemTextW(hwndDlg, IDOK, L"Save");
                SetDlgItemTextW(hwndDlg, IDCANCEL, L"Cancel");
            }
            RefreshModernDialogStyle(hwndDlg, false);
            ApplyShorthandEditorThemeAndSyntax(hwndDlg);
            HWND rules_edit = GetDlgItem(hwndDlg, IDC_EDIT_SHORTHAND_RULES);
            if (rules_edit) {
                SetFocus(rules_edit);
                SendMessageW(rules_edit, EM_SETSEL, 0, 0);
                return FALSE;
            }
            return TRUE;
        }
        case WM_COMMAND: {
            WORD controlId = LOWORD(wParam);
            if (controlId == IDC_EDIT_SHORTHAND_RULES &&
                HIWORD(wParam) == EN_CHANGE) {
                SetTimer(hwndDlg, kShorthandSyntaxTimerId, 90, nullptr);
                return TRUE;
            } else if (controlId == IDOK) {
                std::wstring content = GetDlgItemTextString(hwndDlg, IDC_EDIT_SHORTHAND_RULES);
                const ShorthandParseResult parsed =
                    ParseShorthandRules(content);
                if (parsed.limit_exceeded_lines != 0) {
                    MessageBoxW(
                        hwndDlg,
                        L"Bảng gõ tắt vượt giới hạn an toàn (tối đa 4096 quy tắc, khóa 128 ký tự, nội dung 16384 ký tự). Hãy rút gọn rồi lưu lại.",
                        L"Neokey",
                        MB_OK | MB_ICONERROR);
                    return TRUE;
                }

                // Save rules
                std::wstring filePath = GetShorthandFilePath(nullptr);
                if (WriteShorthandFile(filePath, content)) {
                    TouchConfigRevision();
                    g_trayConfigCache.Invalidate();
                } else {
                    MessageBoxW(
                        hwndDlg,
                        L"Không thể lưu bảng gõ tắt. Hãy kiểm tra quyền ghi và dung lượng ổ đĩa.",
                        L"Neokey",
                        MB_OK | MB_ICONERROR);
                    return TRUE;
                }

                EndDialog(hwndDlg, IDOK);
                return TRUE;
            } else if (controlId == IDCANCEL) {
                EndDialog(hwndDlg, IDCANCEL);
                return TRUE;
            } else if (controlId == IDC_BUTTON_SHORTHAND_GUIDE) {
                const bool vietnamese =
                    GetWindowLongPtrW(hwndDlg, DWLP_USER) == 0;
                MessageBoxW(hwndDlg, ShorthandGuideText(vietnamese),
                            vietnamese ? L"Hướng dẫn gõ tắt" : L"Shorthand guide",
                            MB_OK | MB_ICONINFORMATION);
                return TRUE;
            } else if (controlId == IDC_BUTTON_IMPORT) {
                WCHAR szFile[MAX_PATH] = { 0 };
                OPENFILENAMEW ofn = { 0 };
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwndDlg;
                ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
                ofn.lpstrFile = szFile;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
                if (GetOpenFileNameW(&ofn)) {
                    std::wstring content = ReadShorthandFile(szFile);
                    SetDlgItemTextW(hwndDlg, IDC_EDIT_SHORTHAND_RULES, content.c_str());
                }
                return TRUE;
            } else if (controlId == IDC_BUTTON_EXPORT) {
                WCHAR szFile[MAX_PATH] = { 0 };
                OPENFILENAMEW ofn = { 0 };
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwndDlg;
                ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
                ofn.lpstrFile = szFile;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY;
                if (GetSaveFileNameW(&ofn)) {
                    // Force text extension if not present
                    std::wstring exportPath = szFile;
                    if (exportPath.find(L'.') == std::wstring::npos) {
                        exportPath += L".txt";
                    }
                    std::wstring content = GetDlgItemTextString(hwndDlg, IDC_EDIT_SHORTHAND_RULES);
                    if (!WriteShorthandFile(exportPath, content)) {
                        MessageBoxW(
                            hwndDlg,
                            L"Không thể xuất bảng gõ tắt tới tệp đã chọn.",
                            L"Neokey",
                            MB_OK | MB_ICONERROR);
                    }
                }
                return TRUE;
            }
            break;
        }
        case WM_TIMER:
            if (wParam == kShorthandSyntaxTimerId) {
                KillTimer(hwndDlg, kShorthandSyntaxTimerId);
                ApplyShorthandEditorThemeAndSyntax(hwndDlg);
                return TRUE;
            }
            break;
        case kShorthandRecolorMessage:
            ApplyShorthandEditorThemeAndSyntax(hwndDlg);
            return TRUE;
        case WM_CLOSE: {
            KillTimer(hwndDlg, kShorthandSyntaxTimerId);
            EndDialog(hwndDlg, IDCANCEL);
            return TRUE;
        }
        case WM_NCDESTROY:
            KillTimer(hwndDlg, kShorthandSyntaxTimerId);
            break;
    }
    return FALSE;
}

struct AppProfilesDialogState {
    std::vector<AppInputProfile> profiles;
    std::vector<AppProfilePath> paths;
    core::InputMethod global_method = core::InputMethod::VNI;
    bool vietnamese = true;
};

struct AppProfilesDialogInit {
    core::InputMethod global_method = core::InputMethod::VNI;
    bool vietnamese = true;
};

AppProfilesDialogState* GetAppProfilesDialogState(HWND hwndDlg) {
    return reinterpret_cast<AppProfilesDialogState*>(
        GetWindowLongPtrW(hwndDlg, DWLP_USER));
}

const wchar_t* GetAppInputModeLabel(AppInputMode mode, bool vietnamese) {
    switch (mode) {
        case AppInputMode::Telex:
            return L"Telex";
        case AppInputMode::SimpleTelex:
            return vietnamese ? L"Telex đơn giản" : L"Simple Telex";
        case AppInputMode::VNI:
            return L"VNI";
        case AppInputMode::Off:
        default:
            return vietnamese ? L"Tắt" : L"Off";
    }
}

int AppInputModeToComboIndex(AppInputMode mode) {
    switch (mode) {
        case AppInputMode::Telex:
            return 0;
        case AppInputMode::SimpleTelex:
            return 1;
        case AppInputMode::VNI:
            return 2;
        case AppInputMode::Off:
            return 3;
        default:
            return 2;
    }
}

std::optional<AppInputMode> GetAppInputModeFromCombo(HWND hwndDlg) {
    const LRESULT selected = SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_APP_PROFILE_MODE, CB_GETCURSEL, 0, 0);
    switch (selected) {
        case 0:
            return AppInputMode::Telex;
        case 1:
            return AppInputMode::SimpleTelex;
        case 2:
            return AppInputMode::VNI;
        case 3:
            return AppInputMode::Off;
        default:
            return std::nullopt;
    }
}

std::wstring GetSelectedAppProfileProcess(HWND hwndDlg) {
    HWND list = GetDlgItem(hwndDlg, IDC_LIST_APP_PROFILES);
    const int selected = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (selected < 0) {
        return {};
    }
    wchar_t process_name[MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS + 1] = {};
    LVITEMW item = {};
    item.iSubItem = 0;
    item.pszText = process_name;
    item.cchTextMax = static_cast<int>(
        MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS + 1);
    SendMessageW(
        list, LVM_GETITEMTEXTW, static_cast<WPARAM>(selected),
        reinterpret_cast<LPARAM>(&item));
    return NormalizeProcessName(process_name);
}

void UpdateAppProfilesDialogSelection(HWND hwndDlg) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    if (!state) {
        return;
    }
    const std::wstring process_name = GetSelectedAppProfileProcess(hwndDlg);
    const auto profile = LookupAppInputProfile(state->profiles, process_name);
    EnableWindow(
        GetDlgItem(hwndDlg, IDC_BUTTON_REMOVE_APP_PROFILE),
        profile.has_value());
    if (profile.has_value()) {
        SendDlgItemMessageW(
            hwndDlg, IDC_COMBO_APP_PROFILE_MODE, CB_SETCURSEL,
            AppInputModeToComboIndex(AppInputModeForProfile(*profile)), 0);
    }
}

void RefreshAppProfilesList(
    HWND hwndDlg,
    std::wstring_view process_to_select = {}) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    if (!state) {
        return;
    }
    state->profiles = NormalizeAppInputProfiles(state->profiles);
    const std::wstring selected_name = NormalizeProcessName(
        std::wstring(process_to_select));
    HWND list = GetDlgItem(hwndDlg, IDC_LIST_APP_PROFILES);
    ListView_DeleteAllItems(list);

    int selected_row = -1;
    for (size_t i = 0; i < state->profiles.size(); ++i) {
        const AppInputProfile& profile = state->profiles[i];
        LVITEMW item = {};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = const_cast<wchar_t*>(profile.process_name.c_str());
        const int row = static_cast<int>(SendMessageW(
            list, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item)));
        if (row < 0) {
            continue;
        }
        const wchar_t* mode = GetAppInputModeLabel(
            AppInputModeForProfile(profile), state->vietnamese);
        LVITEMW mode_item = {};
        mode_item.iSubItem = 1;
        mode_item.pszText = const_cast<wchar_t*>(mode);
        SendMessageW(
            list, LVM_SETITEMTEXTW, static_cast<WPARAM>(row),
            reinterpret_cast<LPARAM>(&mode_item));
        const std::wstring path =
            LookupAppProfilePath(state->paths, profile.process_name)
                .value_or(std::wstring());
        LVITEMW path_item = {};
        path_item.iSubItem = 2;
        path_item.pszText = const_cast<wchar_t*>(path.c_str());
        SendMessageW(
            list, LVM_SETITEMTEXTW, static_cast<WPARAM>(row),
            reinterpret_cast<LPARAM>(&path_item));
        if (!selected_name.empty() && profile.process_name == selected_name) {
            selected_row = row;
        }
    }

    if (selected_row >= 0) {
        ListView_SetItemState(
            list, selected_row, LVIS_SELECTED | LVIS_FOCUSED,
            LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(list, selected_row, FALSE);
    }
    UpdateAppProfilesDialogSelection(hwndDlg);
}

void TranslateAppProfilesDialog(HWND hwndDlg) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    if (!state) {
        return;
    }
    if (state->vietnamese) {
        SetWindowTextW(hwndDlg, L"Thiết lập theo ứng dụng");
        SetDlgItemTextW(
            hwndDlg, IDC_STATIC_APP_PROFILES_DESC,
            L"Chọn kiểu gõ cho từng ứng dụng. Xóa một dòng để kế thừa thiết lập chung.");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_APP_PROFILE_MODE, L"Kiểu gõ:");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_ADD_CURRENT_APP, L"Thêm hiện tại");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_BROWSE_APP, L"Chọn tệp...");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_REMOVE_APP_PROFILE, L"Xóa");
        SetDlgItemTextW(
            hwndDlg, IDC_BUTTON_PRUNE_MISSING_APPS,
            L"Xóa app đã gỡ cài");
        SetDlgItemTextW(
            hwndDlg, IDC_BUTTON_RESET_APP_METHODS,
            L"Đặt lại theo kiểu gõ chung");
        SetDlgItemTextW(hwndDlg, IDCANCEL, L"Hủy");
    } else {
        SetWindowTextW(hwndDlg, L"Per-app Typing Modes");
        SetDlgItemTextW(
            hwndDlg, IDC_STATIC_APP_PROFILES_DESC,
            L"Choose a typing mode for each app. Remove a row to inherit global settings.");
        SetDlgItemTextW(hwndDlg, IDC_STATIC_APP_PROFILE_MODE, L"Mode:");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_ADD_CURRENT_APP, L"Add current");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_BROWSE_APP, L"Browse...");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_REMOVE_APP_PROFILE, L"Remove");
        SetDlgItemTextW(
            hwndDlg, IDC_BUTTON_PRUNE_MISSING_APPS, L"Remove missing apps");
        SetDlgItemTextW(
            hwndDlg, IDC_BUTTON_RESET_APP_METHODS, L"Reset all to global mode");
        SetDlgItemTextW(hwndDlg, IDCANCEL, L"Cancel");
    }
    SetDlgItemTextW(hwndDlg, IDOK, L"OK");

    const int previous_mode = static_cast<int>(SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_APP_PROFILE_MODE, CB_GETCURSEL, 0, 0));
    SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_APP_PROFILE_MODE, CB_RESETCONTENT, 0, 0);
    for (const AppInputMode mode : {
             AppInputMode::Telex, AppInputMode::SimpleTelex,
             AppInputMode::VNI, AppInputMode::Off}) {
        SendDlgItemMessageW(
            hwndDlg, IDC_COMBO_APP_PROFILE_MODE, CB_ADDSTRING, 0,
            reinterpret_cast<LPARAM>(
                GetAppInputModeLabel(mode, state->vietnamese)));
    }
    const int default_mode = AppInputModeToComboIndex(
        AppInputModeForMethod(state->global_method));
    SendDlgItemMessageW(
        hwndDlg, IDC_COMBO_APP_PROFILE_MODE, CB_SETCURSEL,
        previous_mode >= 0 && previous_mode <= 3
            ? previous_mode
            : default_mode,
        0);
}

void InitializeAppProfilesList(HWND hwndDlg) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    HWND list = GetDlgItem(hwndDlg, IDC_LIST_APP_PROFILES);
    ListView_SetExtendedListViewStyle(
        list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    RECT rect = {};
    GetClientRect(list, &rect);
    const int total_width = rect.right - rect.left;
    const int mode_width = total_width * 18 / 100;
    const int path_width = total_width * 52 / 100;

    LVCOLUMNW column = {};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.cx = total_width - mode_width - path_width - 4;
    column.pszText = const_cast<wchar_t*>(
        state && state->vietnamese ? L"Ứng dụng" : L"App");
    SendMessageW(
        list, LVM_INSERTCOLUMNW, 0,
        reinterpret_cast<LPARAM>(&column));
    column.iSubItem = 1;
    column.cx = mode_width;
    column.pszText = const_cast<wchar_t*>(
        state && state->vietnamese ? L"Kiểu gõ" : L"Mode");
    SendMessageW(
        list, LVM_INSERTCOLUMNW, 1,
        reinterpret_cast<LPARAM>(&column));
    // Last known location. Blank means Neokey never saw where this app lives,
    // which is normal for an old rule and costs only accuracy in the
    // "remove missing apps" check.
    column.iSubItem = 2;
    column.cx = path_width;
    column.pszText = const_cast<wchar_t*>(
        state && state->vietnamese ? L"Đường dẫn" : L"Location");
    SendMessageW(
        list, LVM_INSERTCOLUMNW, 2,
        reinterpret_cast<LPARAM>(&column));
}

void ShowInvalidAppProfileMessage(HWND hwndDlg) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    const bool vietnamese = state && state->vietnamese;
    MessageBoxW(
        hwndDlg,
        vietnamese
            ? L"Không thể thêm ứng dụng này. Hãy chọn một tệp .exe hợp lệ không thuộc tiến trình hệ thống của Windows hoặc Neokey."
            : L"This app cannot be added. Choose a valid .exe that is not a Windows or Neokey system process.",
        vietnamese ? L"Ứng dụng không hợp lệ" : L"Invalid app",
        MB_OK | MB_ICONWARNING);
}

// Nothing ever removes a rule on its own, so the list can genuinely fill up.
// A full list used to answer with the same silence as an invalid file name.
void ShowAppProfileListFullMessage(HWND hwndDlg) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    const bool vietnamese = state && state->vietnamese;
    wchar_t text[512];
    swprintf(
        text, 512,
        vietnamese
            ? L"Danh sách ứng dụng đã đầy (%zu mục), không thêm được nữa.\n\n"
              L"Hãy xoá bớt những ứng dụng không còn dùng rồi thử lại."
            : L"The app list is full (%zu entries), so nothing more can be "
              L"added.\n\nRemove some apps you no longer use, then try again.",
        MAX_APP_INPUT_PROFILE_RULES);
    MessageBoxW(
        hwndDlg, text,
        vietnamese ? L"Danh sách đã đầy" : L"App list is full",
        MB_OK | MB_ICONWARNING);
}

// Nothing tells us where an app lives - a rule stores only the executable
// name - so "is it still installed" is answered three cheap ways and treated
// as YES if any of them says so. Deliberately generous: leaving a stale rule
// costs nothing, while dropping a rule for an app that is merely installed
// somewhere unusual throws away a setting the user made by hand. Portable
// programs and games often live outside PATH with no App Paths entry, which is
// why the result is shown for confirmation rather than acted on directly.
bool AppExecutableLooksInstalled(
    const std::wstring& exe_name,
    const std::wstring& known_path) {
    if (exe_name.empty()) {
        return true;
    }

    // 0. Where we last saw it. Only trusted when the file is still there, so an
    // app that moved to a new versioned folder simply falls through to the
    // searches below rather than being called missing.
    if (!known_path.empty()) {
        const DWORD attributes = GetFileAttributesW(known_path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return true;
        }
    }

    // 1. The App Paths registry, the way ShellExecute resolves a bare name.
    const std::wstring key_path =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + exe_name;
    for (const HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        for (const REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
            HKEY key = nullptr;
            if (RegOpenKeyExW(root, key_path.c_str(), 0, KEY_READ | view,
                              &key) == ERROR_SUCCESS) {
                RegCloseKey(key);
                return true;
            }
        }
    }

    // 2. PATH and the system directories.
    wchar_t resolved[MAX_PATH] = {};
    if (SearchPathW(nullptr, exe_name.c_str(), nullptr, MAX_PATH, resolved,
                    nullptr) != 0) {
        return true;
    }

    // 3. Running right now, which settles it whatever the other two say.
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        bool running = false;
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, exe_name.c_str()) == 0) {
                    running = true;
                    break;
                }
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
        if (running) {
            return true;
        }
    }
    return false;
}

std::vector<std::wstring> FindMissingAppProfiles(
    const std::vector<AppInputProfile>& profiles,
    const std::vector<AppProfilePath>& paths) {
    std::vector<std::wstring> missing;
    for (const auto& profile : profiles) {
        const std::wstring known =
            LookupAppProfilePath(paths, profile.process_name)
                .value_or(std::wstring());
        if (!AppExecutableLooksInstalled(profile.process_name, known)) {
            missing.push_back(profile.process_name);
        }
    }
    return missing;
}

void PruneMissingAppProfiles(HWND hwndDlg) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    if (!state) {
        return;
    }
    const bool vietnamese = state->vietnamese;
    const std::vector<std::wstring> missing =
        FindMissingAppProfiles(state->profiles, state->paths);
    if (missing.empty()) {
        MessageBoxW(
            hwndDlg,
            vietnamese
                ? L"Mọi ứng dụng trong danh sách đều còn trên máy."
                : L"Every app in the list is still on this machine.",
            vietnamese ? L"Không có gì để xóa" : L"Nothing to remove",
            MB_OK | MB_ICONINFORMATION);
        return;
    }

    // Name every rule before removing it: the check can be wrong, and these are
    // settings the user made.
    std::wstring text = vietnamese
        ? L"Không tìm thấy những ứng dụng này trên máy:\n\n"
        : L"These apps were not found on this machine:\n\n";
    const size_t shown = missing.size() < 20 ? missing.size() : 20;
    for (size_t i = 0; i < shown; ++i) {
        text += L"    " + missing[i] + L"\n";
    }
    if (missing.size() > shown) {
        wchar_t more[128];
        swprintf(
            more, 128,
            vietnamese ? L"    ... và %zu ứng dụng khác\n"
                       : L"    ... and %zu more\n",
            missing.size() - shown);
        text += more;
    }
    text += vietnamese
        ? L"\nMột ứng dụng cài ở thư mục riêng, hoặc bản portable, có thể bị "
          L"nhận nhầm là đã gỡ. Xóa các quy tắc này?"
        : L"\nAn app installed in an unusual folder, or a portable one, can be "
          L"mistaken for uninstalled. Remove these rules?";

    if (MessageBoxW(
            hwndDlg, text.c_str(),
            vietnamese ? L"Xóa ứng dụng không còn tồn tại"
                       : L"Remove missing apps",
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        return;
    }

    for (const auto& name : missing) {
        RemoveAppInputProfile(state->profiles, name);
    }
    PruneAppProfilePathsToProfiles(state->paths, state->profiles);
    RefreshAppProfilesList(hwndDlg);
}

enum class AddAppProfileResult { Added, Invalid, ListFull };

AddAppProfileResult AddOrUpdateManualAppProfile(
    HWND hwndDlg,
    std::wstring_view process_name,
    std::wstring_view full_path = {}) {
    AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
    const auto mode = GetAppInputModeFromCombo(hwndDlg);
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    if (!state || !mode.has_value() ||
        !IsConfigurableAppProcessName(normalized)) {
        return AddAppProfileResult::Invalid;
    }
    if (IsAppInputProfileListFull(state->profiles, normalized)) {
        return AddAppProfileResult::ListFull;
    }
    // Manual: a rule touched in this window belongs to the user from now on,
    // which is what keeps the automatic machinery from clearing it later.
    UpsertManualAppInputMode(
        state->profiles, normalized, *mode, state->global_method);
    if (!LookupAppInputProfile(state->profiles, normalized).has_value()) {
        return AddAppProfileResult::Invalid;
    }
    if (!full_path.empty()) {
        UpsertAppProfilePath(state->paths, normalized, full_path);
    }
    RefreshAppProfilesList(hwndDlg, normalized);
    return AddAppProfileResult::Added;
}

void ReportAddAppProfileResult(HWND hwndDlg, AddAppProfileResult result) {
    if (result == AddAppProfileResult::ListFull) {
        ShowAppProfileListFullMessage(hwndDlg);
    } else if (result == AddAppProfileResult::Invalid) {
        ShowInvalidAppProfileMessage(hwndDlg);
    }
}

INT_PTR CALLBACK AppProfilesDialogProc(
    HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    INT_PTR modern_result = FALSE;
    if (TryHandleModernDialogMessage(
            hwndDlg, uMsg, wParam, lParam, false, modern_result)) {
        return modern_result;
    }
    switch (uMsg) {
        case WM_INITDIALOG: {
            const IMEConfig config = LoadConfigFromRegistry();
            const auto* init = reinterpret_cast<const AppProfilesDialogInit*>(
                lParam);
            core::InputMethod global_method = config.input_method;
            bool vietnamese = config.typing_mode == 0;
            if (init) {
                global_method = init->global_method;
                vietnamese = init->vietnamese;
            }
            auto* state = new (std::nothrow) AppProfilesDialogState{
                NormalizeAppInputProfiles(config.app_input_profiles),
                NormalizeAppProfilePaths(config.app_profile_paths),
                global_method,
                vietnamese};
            if (!state) {
                EndDialog(hwndDlg, IDCANCEL);
                return TRUE;
            }
            SetWindowLongPtrW(
                hwndDlg, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
            TranslateAppProfilesDialog(hwndDlg);
            InitializeAppProfilesList(hwndDlg);
            RefreshAppProfilesList(hwndDlg);
            RefreshModernDialogStyle(hwndDlg, false);
            return TRUE;
        }
        case WM_NOTIFY: {
            const auto* header = reinterpret_cast<const NMHDR*>(lParam);
            if (header && header->idFrom == IDC_LIST_APP_PROFILES &&
                header->code == LVN_ITEMCHANGED) {
                UpdateAppProfilesDialogSelection(hwndDlg);
            }
            break;
        }
        case WM_COMMAND: {
            const WORD control_id = LOWORD(wParam);
            const WORD notification = HIWORD(wParam);
            AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
            if (control_id == IDOK && state) {
                IMEConfig config = LoadConfigFromRegistry();
                config.app_input_profiles = NormalizeAppInputProfiles(
                    state->profiles);
                config.app_profile_paths = state->paths;
                if (!SaveConfigWithFeedback(hwndDlg, config)) {
                    return TRUE;
                }
                EndDialog(hwndDlg, IDOK);
                return TRUE;
            }
            if (control_id == IDCANCEL) {
                EndDialog(hwndDlg, IDCANCEL);
                return TRUE;
            }
            if (control_id == IDC_BUTTON_ADD_CURRENT_APP) {
                ReportAddAppProfileResult(
                    hwndDlg,
                    AddOrUpdateManualAppProfile(
                        hwndDlg, g_lastActiveProcessName,
                        g_lastActiveProcessPath));
                return TRUE;
            }
            if (control_id == IDC_BUTTON_BROWSE_APP) {
                wchar_t file_path[MAX_PATH] = {};
                const wchar_t filter_vi[] =
                    L"Ứng dụng (*.exe)\0*.exe\0";
                const wchar_t filter_en[] =
                    L"Applications (*.exe)\0*.exe\0";
                OPENFILENAMEW ofn = {};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwndDlg;
                ofn.lpstrFile = file_path;
                ofn.nMaxFile = MAX_PATH;
                ofn.lpstrFilter = state && state->vietnamese
                    ? filter_vi
                    : filter_en;
                ofn.nFilterIndex = 1;
                ofn.lpstrDefExt = L"exe";
                ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST |
                    OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) {
                    ReportAddAppProfileResult(
                        hwndDlg,
                        AddOrUpdateManualAppProfile(
                            hwndDlg, file_path, file_path));
                }
                return TRUE;
            }
            if (control_id == IDC_BUTTON_PRUNE_MISSING_APPS) {
                PruneMissingAppProfiles(hwndDlg);
                return TRUE;
            }
            if (control_id == IDC_BUTTON_RESET_APP_METHODS && state) {
                // Counted before anything is asked, so the question names a
                // number rather than a possibility, and says nothing at all
                // when there is nothing to do.
                std::vector<AppInputProfile> preview = state->profiles;
                const size_t affected = vn_ime::ResetAppInputMethodsToGlobal(
                    preview, state->global_method);
                // Named through the same mapping the list column uses, so the
                // question cannot say one thing and the rows another.
                const AppInputProfile global_shape{
                    L"global", true, state->global_method,
                    AppInputProfileOrigin::Manual};
                const wchar_t* global_name = GetAppInputModeLabel(
                    AppInputModeForProfile(global_shape), state->vietnamese);
                if (affected == 0) {
                    MessageBoxW(
                        hwndDlg,
                        state->vietnamese
                            ? L"Mọi ứng dụng đã dùng kiểu gõ chung rồi."
                            : L"Every app already uses the global mode.",
                        L"Neokey", MB_OK | MB_ICONINFORMATION);
                    return TRUE;
                }
                wchar_t question[512];
                if (state->vietnamese) {
                    swprintf_s(
                        question,
                        L"Đặt %zu ứng dụng về kiểu gõ chung (%ls)?\n\n"
                        L"Ứng dụng đang tắt vẫn tắt. Không hoàn tác được.",
                        affected, global_name);
                } else {
                    swprintf_s(
                        question,
                        L"Set %zu app%ls to the global mode (%ls)?\n\n"
                        L"Apps that are switched off stay off. This cannot be "
                        L"undone.",
                        affected, affected == 1 ? L"" : L"s",
                        global_name);
                }
                if (MessageBoxW(hwndDlg, question, L"Neokey",
                                MB_OKCANCEL | MB_ICONQUESTION) != IDOK) {
                    return TRUE;
                }
                state->profiles = std::move(preview);
                RefreshAppProfilesList(
                    hwndDlg, GetSelectedAppProfileProcess(hwndDlg));
                return TRUE;
            }
            if (control_id == IDC_BUTTON_REMOVE_APP_PROFILE && state) {
                const std::wstring process_name =
                    GetSelectedAppProfileProcess(hwndDlg);
                if (RemoveAppInputProfile(
                        state->profiles, process_name)) {
                    PruneAppProfilePathsToProfiles(
                        state->paths, state->profiles);
                    RefreshAppProfilesList(hwndDlg);
                }
                return TRUE;
            }
            if (control_id == IDC_COMBO_APP_PROFILE_MODE &&
                notification == CBN_SELCHANGE && state) {
                const std::wstring process_name =
                    GetSelectedAppProfileProcess(hwndDlg);
                const auto mode = GetAppInputModeFromCombo(hwndDlg);
                if (!process_name.empty() && mode.has_value()) {
                    UpsertManualAppInputMode(
                        state->profiles, process_name, *mode,
                        state->global_method);
                    RefreshAppProfilesList(hwndDlg, process_name);
                }
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            EndDialog(hwndDlg, IDCANCEL);
            return TRUE;
        case WM_NCDESTROY: {
            AppProfilesDialogState* state = GetAppProfilesDialogState(hwndDlg);
            SetWindowLongPtrW(hwndDlg, DWLP_USER, 0);
            delete state;
            break;
        }
    }
    return FALSE;
}

// Three lists in one dialog, one at a time. Stacked, they ran past the bottom
// of a laptop screen and under the taskbar; a tab strip makes the dialog the
// height of its tallest list rather than the sum of all three.
void ShowAppListTab(HWND hwndDlg, int tab) {
    constexpr int kEdits[] = {
        IDC_EDIT_DIRECT_APPS, IDC_EDIT_NATIVE_CLASSES, IDC_EDIT_ENTER_APPS};
    constexpr int kButtons[] = {
        IDC_BUTTON_TAB_DIRECT, IDC_BUTTON_TAB_CLASSES, IDC_BUTTON_TAB_ENTER};
    SetPropW(
        hwndDlg, kAppListTabProperty,
        reinterpret_cast<HANDLE>(static_cast<intptr_t>(tab)));
    for (int i = 0; i < 3; ++i) {
        // The marker stays hidden either way - it is a rectangle for the
        // painter, never a control. Only the edit box is shown or hidden.
        if (HWND edit = GetDlgItem(hwndDlg, kEdits[i])) {
            ShowWindow(edit, (i + 1) == tab ? SW_SHOW : SW_HIDE);
        }
        if (HWND button = GetDlgItem(hwndDlg, kButtons[i])) {
            InvalidateRect(button, nullptr, TRUE);
        }
    }
    InvalidateRect(hwndDlg, nullptr, TRUE);
}

void InitAppListTabs(HWND hwndDlg, bool vietnamese) {
    const wchar_t* labels[3] = {
        vietnamese ? L"Direct inline/commit" : L"Direct inline/commit",
        vietnamese ? L"Lớp cửa sổ giữ nguyên" : L"Native window classes",
        vietnamese ? L"Trả phím Enter" : L"Enter handed back",
    };
    constexpr int kButtons[] = {
        IDC_BUTTON_TAB_DIRECT, IDC_BUTTON_TAB_CLASSES, IDC_BUTTON_TAB_ENTER};
    for (int i = 0; i < 3; ++i) {
        SetDlgItemTextW(hwndDlg, kButtons[i], labels[i]);
    }
    ShowAppListTab(hwndDlg, 1);
}

INT_PTR CALLBACK DirectAppsDialogProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    INT_PTR modern_result = FALSE;
    if (TryHandleModernDialogMessage(
            hwndDlg, uMsg, wParam, lParam, false, modern_result)) {
        return modern_result;
    }
    switch (uMsg) {
        case WM_INITDIALOG: {
            HideSurfaceLayoutMarkers(hwndDlg);
            SendDlgItemMessage(hwndDlg, IDC_EDIT_DIRECT_APPS, EM_SETLIMITTEXT, 1024 * 1024, 0);
            IMEConfig config = LoadConfigFromRegistry();
            SetWindowLongPtrW(hwndDlg, DWLP_USER, config.typing_mode);
            config.direct_apps = NormalizeDirectAppsList(config.direct_apps);
            std::wstring text = ProcessListToText(config.direct_apps);
            SetDlgItemTextW(hwndDlg, IDC_EDIT_DIRECT_APPS, text.c_str());

            SendDlgItemMessage(hwndDlg, IDC_EDIT_NATIVE_CLASSES, EM_SETLIMITTEXT, 1024 * 1024, 0);
            config.native_surface_classes =
                NormalizeWindowClassList(config.native_surface_classes);
            SetDlgItemTextW(hwndDlg, IDC_EDIT_NATIVE_CLASSES,
                            ProcessListToText(config.native_surface_classes).c_str());

            SendDlgItemMessage(hwndDlg, IDC_EDIT_ENTER_APPS, EM_SETLIMITTEXT, 1024 * 1024, 0);
            config.native_enter_apps =
                NormalizeProcessList(config.native_enter_apps);
            SetDlgItemTextW(hwndDlg, IDC_EDIT_ENTER_APPS,
                            ProcessListToText(config.native_enter_apps).c_str());

            // Translate dialog UI based on config.typing_mode
            if (config.typing_mode == 0) { // VIE
                SetWindowTextW(hwndDlg, L"Ứng dụng Direct Inline/Commit");
                SetDlgItemTextW(hwndDlg, IDC_STATIC_DIRECT_DESC, L"Mỗi dòng nhập một tiến trình kèm chế độ. Ví dụ:\n- app.exe hoặc app.exe:inline (Direct Inline, hoàn tác khi bấm ESC)\n- app.exe:commit (Direct Commit, không chặn phím ESC)\n- app.exe:sendkey (gõ thẳng bằng phím giả - dùng cho app tự vẽ chữ như Photoshop, không hiện ô soạn thảo)\n- app.exe:composition (gõ như thường, bỏ chế độ phím giả Neokey tự chọn cho app)\nCác app mặc định (notepad++, explorer, filezilla) tự động hỗ trợ direct inline/commit.");
                SetDlgItemTextW(hwndDlg, IDOK, L"OK");
                SetDlgItemTextW(hwndDlg, IDCANCEL, L"Hủy bỏ");
            } else { // ENG
                SetWindowTextW(hwndDlg, L"Direct Inline/Commit Applications");
                SetDlgItemTextW(hwndDlg, IDC_STATIC_DIRECT_DESC, L"One process name with mode per line. Example:\n- app.exe or app.exe:inline (Direct Inline, reverted on ESC)\n- app.exe:commit (Direct Commit, ESC is not eaten)\n- app.exe:sendkey (typed as real keys - for apps that draw their own text, such as Photoshop; no composition box)\n- app.exe:composition (typed normally, overriding the real-key mode Neokey picks for some apps)\nDefault apps (notepad++, explorer, filezilla) are supported automatically.");
                SetDlgItemTextW(hwndDlg, IDOK, L"OK");
                SetDlgItemTextW(hwndDlg, IDCANCEL, L"Cancel");
            }
            InitAppListTabs(hwndDlg, config.typing_mode == 0);
            RefreshModernDialogStyle(hwndDlg, false);
            return TRUE;
        }
        case WM_COMMAND: {
            WORD controlId = LOWORD(wParam);
            if (const int tab = AppListTabForButton(controlId)) {
                ShowAppListTab(hwndDlg, tab);
                return TRUE;
            }
            if (controlId == IDOK) {
                IMEConfig config = LoadConfigFromRegistry();
                std::wstring text = GetDlgItemTextString(hwndDlg, IDC_EDIT_DIRECT_APPS);
                config.direct_apps = ParseDirectAppsListText(text);
                config.native_surface_classes = NormalizeWindowClassList(
                    ParseProcessListText(
                        GetDlgItemTextString(hwndDlg, IDC_EDIT_NATIVE_CLASSES)));
                config.native_enter_apps = NormalizeProcessList(
                    ParseProcessListText(
                        GetDlgItemTextString(hwndDlg, IDC_EDIT_ENTER_APPS)));

                if (!SaveConfigWithFeedback(hwndDlg, config)) {
                    return TRUE;
                }
                EndDialog(hwndDlg, IDOK);
                return TRUE;
            } else if (controlId == IDCANCEL) {
                EndDialog(hwndDlg, IDCANCEL);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE: {
            EndDialog(hwndDlg, IDCANCEL);
            return TRUE;
        }
        case WM_DESTROY: {
            RemovePropW(hwndDlg, kConfigPageProperty);
            RemovePropW(hwndDlg, kAppListTabProperty);
            break;
        }
    }
    return FALSE;
}

#define WM_TRAYICON_MSG             (WM_USER + 100)
#define WM_USER_SHOW_SETTINGS       (WM_USER + 101)
#define WM_USER_CONFIG_CHANGED      (WM_USER + 102)
// Posted by the release-check worker with a heap-allocated version string the
// window takes ownership of.
#define WM_USER_UPDATE_AVAILABLE    (WM_USER + 103)
// Posted the moment Windows says the foreground window changed, so the icon does
// not wait for the next poll. See ForegroundChangedProc.
#define WM_USER_FOREGROUND_CHANGED  (WM_USER + 104)

inline constexpr UINT_PTR kForegroundPollTimerId = 1;

// Slow enough that walking the process list costs nothing next to the 200ms
// foreground poll it rides on, quick enough that the warning arrives while the
// user is still wondering why their typing broke.
inline constexpr ULONGLONG kCompetingImeScanIntervalMs = 20000;
inline constexpr UINT_PTR kTraySingleClickTimerId = 2;

// After an unlock the session is checked twice: Windows may carry the lock
// screen's input method in a moment after it says the session is unlocked,
// and the desktop may not have a foreground window yet at the first look.
inline constexpr UINT_PTR kUnlockInputTimerId = 3;
inline constexpr UINT kUnlockFirstCheckMs = 1000;
inline constexpr UINT kUnlockSecondCheckMs = 3000;
int g_unlockChecksLeft = 0;

// The competing input method scan (FindRunningCompetingVietnameseIme): when it
// last ran, and the one its balloon last warned about. An unlock clears both.
ULONGLONG g_lastCompetingImeScanTick = 0;
std::wstring g_warnedCompetingIme;

// Windows carries the input method of the sign-in and lock screens into the
// session, and Neokey does not run there, so a session can come back on ENG US
// though Neokey is this user's default: after a restart, and after the screen
// locked by itself. Puts it back (setup::RestoreNeokeyAtSignIn) and says what
// it found; `moment` names the occasion in the log.
void RestoreDefaultInputAfter(const wchar_t* moment) {
    HKL session_layout = nullptr;
    HKL foreground_layout = nullptr;
    HRESULT activation = S_FALSE;
    const bool switched =
        setup::RestoreNeokeyAtSignIn(session_layout, foreground_layout, activation);
    vn_ime::logger::LogFormat(
        vn_ime::logger::Level::Info,
        L"%ls input: session default %08IX, foreground %08IX, %ls (TSF %08lX)",
        moment,
        reinterpret_cast<ULONG_PTR>(session_layout),
        reinterpret_cast<ULONG_PTR>(foreground_layout),
        switched ? L"switched to Neokey, the default"
                 : L"left as it is",
        static_cast<unsigned long>(activation));
}

// Identifier for the system-wide Alt+Z registration. Scoped to this window, so
// any value is fine as long as it is stable.
inline constexpr int kGlobalHotkeyId = 1;

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

HWND g_hwndTray = nullptr;
HWND g_hwndDlg = nullptr;
bool g_isDialogActive = false;
HICON g_hIconV = nullptr;
HICON g_hIconE = nullptr;
HICON g_hDlgIconBig = nullptr;
HICON g_hDlgIconSmall = nullptr;
std::wstring g_lastActiveProcessName;
// Full image path of the same process, so a rule added from here can record
// where the app lives. Advisory - see REG_VAL_APP_PROFILE_PATHS.
std::wstring g_lastActiveProcessPath;
HWND g_lastForegroundHwnd = nullptr;
TrayClickState g_trayClickState;
GlobalHotkeyState g_globalHotkeyState;
ULONGLONG g_lastGlobalHotkeyRetryTick = 0;

HANDLE g_registryWatchThread = nullptr;
HANDLE g_registryWatchShutdownEvent = nullptr;
HANDLE g_registryWatchEvent = nullptr;

ResolvedAppInputProfile ResolveTrayAppInputProfile(
    const IMEConfig& config) {
    return ResolveEffectiveAppInputProfile(
        config.enable_app_input_profiles,
        config.app_input_profiles,
        g_lastActiveProcessName,
        config.typing_mode == 0,
        config.input_method);
}

// A rule made from here should carry the same location hint the DLL records,
// otherwise "remove apps that are no longer installed" cannot see where an app
// picked from the tray or the hotkey lives.
bool RecordActiveAppProfilePath(
    IMEConfig& config, AppInputUpdateTarget target) {
    return target != AppInputUpdateTarget::Global &&
           UpsertAppProfilePath(
               config.app_profile_paths, g_lastActiveProcessName,
               g_lastActiveProcessPath);
}

// Which controls belong to which page.
//
// Written out rather than derived, because the grouping is a claim about what a
// person is looking for - correction rules together, the things that decide how
// Vietnamese is typed together - and no property of a control says that.
//
// The cost of writing it out is that a control can be left off every list, in
// which case ShowConfigPage never hides it and it is drawn over every page.
// tests/config_dialog_layout_tests.ps1 reads these lists against the dialog
// template and fails on that, and on two controls overlapping within one page.
constexpr int kConfigPageCorrection[] = {
    IDC_GROUP_OPTIONS, IDC_STATIC_CORRECTION_LEVEL, IDC_COMBO_CORRECTION_LEVEL,
    IDC_BUTTON_CORRECTION_HELP, IDC_CHECK_SMART_UNDO,
    IDC_CHECK_AUTO_WORD_SEGMENTATION, IDC_STATIC_PROTECTION_COLUMN,
    IDC_STATIC_ENGLISH_PROTECTION, IDC_COMBO_ENGLISH_PROTECTION,
    IDC_CHECK_SMART_CONTEXT_PROTECTION, IDC_CHECK_ENABLE_FUZZY_INPUT,
    IDC_STATIC_FUZZY_INPUT_STATUS, IDC_BUTTON_FUZZY_INPUT_CONFIG,
};
constexpr int kConfigPageTyping[] = {
    IDC_STATIC_CORRECTION_COLUMN, IDC_CHECK_FREE_TYPING,
    IDC_CHECK_UNDERSCORE_SEPARATOR, IDC_CHECK_AUTO_CAPITALIZE,
    IDC_CHECK_AUTO_SYNTHETIC_FALLBACK, IDC_CHECK_VNI_NUMPAD,
    IDC_CHECK_NEW_STYLE_TONE, IDC_CHECK_QUICK_TELEX,
    IDC_CHECK_ENGLISH_RESTORE_HOTKEY, IDC_CHECK_STRIP_MARKS_ON_BACKSPACE,
    IDC_STATIC_KEYBOARD_LAYOUT, IDC_COMBO_KEYBOARD_LAYOUT,
};
constexpr int kConfigPageUtilities[] = {
    IDC_GROUP_UTILITIES, IDC_CHECK_ENABLE_SHORTHAND,
    IDC_BUTTON_SHORTHAND_TABLE, IDC_STATIC_DIRECT_APPS, IDC_BUTTON_DIRECT_APPS,
};
constexpr int kConfigPageApps[] = {
    IDC_GROUP_APP_PROFILES, IDC_CHECK_ENABLE_APP_PROFILES,
    IDC_BUTTON_APP_PROFILES, IDC_CHECK_AUTO_APP_PROFILES,
    IDC_CHECK_ENABLE_LOG,
};
constexpr int kConfigPageHotkey[] = {
    IDC_GROUP_HOTKEY, IDC_STATIC_HOTKEY_MODE, IDC_RADIO_HOTKEY_CTRL_SHIFT,
    IDC_RADIO_HOTKEY_ALT_Z, IDC_CHECK_DISABLE_WIN_LAYOUT_HOTKEY,
    IDC_STATIC_STARTUP_SECTION, IDC_STATIC_AUTO_START_MODE,
    IDC_COMBO_AUTO_START, IDC_GROUP_LANGUAGE, IDC_COMBO_LANGUAGE,
    IDC_CHECK_SIGN_IN_SCREEN,
};

struct ConfigPage {
    const int* controls;
    size_t count;
    int button;
};

inline constexpr ConfigPage kConfigPages[] = {
    {kConfigPageCorrection, std::size(kConfigPageCorrection),
     IDC_BUTTON_NAV_CORRECTION},
    {kConfigPageTyping, std::size(kConfigPageTyping), IDC_BUTTON_NAV_TYPING},
    {kConfigPageUtilities, std::size(kConfigPageUtilities),
     IDC_BUTTON_NAV_UTILITIES},
    {kConfigPageApps, std::size(kConfigPageApps), IDC_BUTTON_NAV_APPS},
    {kConfigPageHotkey, std::size(kConfigPageHotkey), IDC_BUTTON_NAV_HOTKEY},
};

// ConfigPageForButton answers with a position in this table, and says so by
// hand. Reorder the table without touching it and every click would open the
// wrong page - which looks like a table that is simply in a different order,
// so nothing would seem broken enough to investigate.
static_assert(
    [] {
        for (size_t index = 0; index < std::size(kConfigPages); ++index) {
            if (ConfigPageForButton(kConfigPages[index].button) !=
                static_cast<int>(index) + 1) {
                return false;
            }
        }
        return true;
    }(),
    "each nav button must map to its own page in kConfigPages");

void ShowConfigPage(HWND hwndDlg, int page) {
    if (page < 1 || page > static_cast<int>(std::size(kConfigPages))) {
        page = 1;
    }
    SetPropW(
        hwndDlg, kConfigPageProperty,
        reinterpret_cast<HANDLE>(static_cast<intptr_t>(page)));

    // Redraw is turned off for the whole batch. ShowWindow paints as it goes,
    // and switching a page shows one page and hides the other four - forty-odd
    // controls, each its own pass over the same rectangle, arriving in the
    // order the arrays are written, which is top to bottom. That is what reads
    // as the page wiping in from the top rather than simply being there.
    SendMessageW(hwndDlg, WM_SETREDRAW, FALSE, 0);
    for (size_t index = 0; index < std::size(kConfigPages); ++index) {
        const ConfigPage& entry = kConfigPages[index];
        const bool visible = static_cast<int>(index) + 1 == page;
        for (size_t i = 0; i < entry.count; ++i) {
            if (HWND control = GetDlgItem(hwndDlg, entry.controls[i])) {
                ShowWindow(control, visible ? SW_SHOW : SW_HIDE);
            }
        }
    }
    SendMessageW(hwndDlg, WM_SETREDRAW, TRUE, 0);

    // Then one pass, forced to finish before this returns, over the area that
    // actually changed. The method row, the feature column and the footer are
    // outside it and are left alone.
    RECT page_area{};
    const bool have_area =
        GetChildRectInParent(hwndDlg, IDC_PANEL_OPTIONS, page_area);
    RedrawWindow(
        hwndDlg, have_area ? &page_area : nullptr, nullptr,
        RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);

    // The nav buttons sit outside that area and still have to change: the one
    // that is drawn as selected is the page that was just opened.
    for (const ConfigPage& entry : kConfigPages) {
        if (HWND button = GetDlgItem(hwndDlg, entry.button)) {
            InvalidateRect(button, nullptr, TRUE);
        }
    }
}

// The keypad only carries tones in VNI, where a digit is a tone mark. Under
// Telex a digit is a digit whatever this says, so the box is greyed out rather
// than left looking like a switch that does nothing. It used to sit beside the
// method buttons, where the connection was visible; on a page of its own it has
// to be said some other way.
//
// Alt+Backspace the other way round: it takes back an English word that Telex
// read as Vietnamese, which VNI never does, so it is greyed out there. So is
// dropping marks on Backspace: VNI's marks are digits and always go on the
// first Backspace in a mistyped word, so the box would change nothing.
void UpdateVniNumpadAvailability(HWND hwndDlg) noexcept {
    const bool vni = IsDlgButtonChecked(hwndDlg, IDC_RADIO_VNI) == BST_CHECKED;
    if (HWND check = GetDlgItem(hwndDlg, IDC_CHECK_VNI_NUMPAD)) {
        EnableWindow(check, vni);
        InvalidateRect(check, nullptr, TRUE);
    }
    for (const int telex_only :
         {IDC_CHECK_ENGLISH_RESTORE_HOTKEY, IDC_CHECK_STRIP_MARKS_ON_BACKSPACE}) {
        if (HWND check = GetDlgItem(hwndDlg, telex_only)) {
            EnableWindow(check, !vni);
            InvalidateRect(check, nullptr, TRUE);
        }
    }
}

void SetConfigNavLabels(HWND hwndDlg, bool vietnamese) {
    const wchar_t* labels[] = {
        vietnamese ? L"Sửa lỗi" : L"Correction",
        vietnamese ? L"Gõ tiếng Việt" : L"Vietnamese typing",
        vietnamese ? L"Tiện ích" : L"Utilities",
        vietnamese ? L"Ứng dụng" : L"Applications",
        vietnamese ? L"Phím tắt, khởi động" : L"Hotkey and startup",
    };
    for (size_t index = 0; index < std::size(kConfigPages); ++index) {
        SetDlgItemTextW(hwndDlg, kConfigPages[index].button, labels[index]);
    }
}

bool ApplyTrayInputMode(AppInputMode mode) {
    IMEConfig config = LoadConfigFromRegistry();
    const AppInputUpdateResult result = ApplyUserSelectedInputMode(
        config, g_lastActiveProcessName, mode);
    const bool path_recorded = RecordActiveAppProfilePath(config, result.target);
    const bool saved =
        (result.changed || path_recorded) &&
        SaveConfigWithFeedback(g_hwndTray, config);
    vn_ime::logger::LogFormat(
        vn_ime::logger::Level::Info,
        L"ApplyTrayInputMode: app=%ls mode=%d target=%d changed=%s path=%s "
        L"saved=%s typing_mode=%u",
        g_lastActiveProcessName.empty() ? L"<none>"
                                        : g_lastActiveProcessName.c_str(),
        static_cast<int>(mode), static_cast<int>(result.target),
        result.changed ? L"true" : L"false",
        path_recorded ? L"true" : L"false",
        saved ? L"true" : L"false",
        config.typing_mode);
    return saved;
}

bool ToggleTrayInputMode() {
    IMEConfig config = LoadConfigFromRegistry();
    const AppInputUpdateResult result = ToggleUserInputMode(
        config, g_lastActiveProcessName);
    const bool path_recorded = RecordActiveAppProfilePath(config, result.target);
    const bool saved =
        (result.changed || path_recorded) &&
        SaveConfigWithFeedback(g_hwndTray, config);
    // The icon changing is not the setting changing, and until this line said
    // so there was no way to tell them apart from outside: the registry was
    // watched for ninety seconds across several clicks and never moved once,
    // with no error shown and the icon flipping each time.
    vn_ime::logger::LogFormat(
        vn_ime::logger::Level::Info,
        L"ToggleTrayInputMode: app=%ls target=%d changed=%s path=%s saved=%s "
        L"typing_mode=%u",
        g_lastActiveProcessName.empty() ? L"<none>"
                                        : g_lastActiveProcessName.c_str(),
        static_cast<int>(result.target),
        result.changed ? L"true" : L"false",
        path_recorded ? L"true" : L"false",
        saved ? L"true" : L"false",
        config.typing_mode);
    return saved;
}

std::wstring GetForegroundProcessPath(HWND hwnd) {
    if (!hwnd) {
        return L"";
    }
    DWORD process_id = 0;
    GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id == 0) {
        return L"";
    }
    const HANDLE process = OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (!process) {
        return L"";
    }
    std::wstring path(MAX_APP_PROFILE_PATH_CHARS, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    std::wstring result;
    if (QueryFullProcessImageNameW(process, 0, path.data(), &size) &&
        size > 0) {
        path.resize(size);
        result = std::move(path);
    }
    CloseHandle(process);
    return result;
}

std::wstring GetForegroundProcessName(HWND hwnd) {
    if (!hwnd) {
        return L"";
    }

    DWORD process_id = 0;
    GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id == 0) {
        return L"";
    }

    std::wstring process_name;
    HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (hProcess) {
        std::wstring path(32768, L'\0');
        DWORD size = static_cast<DWORD>(path.size());
        if (QueryFullProcessImageNameW(hProcess, 0, &path[0], &size) && size > 0) {
            path.resize(size);
            // Extract file name
            size_t pos = path.find_last_of(L"\\/");
            if (pos != std::wstring::npos) {
                process_name = path.substr(pos + 1);
            } else {
                process_name = path;
            }
            // Lowercase
            for (wchar_t& c : process_name) {
                c = towlower(c);
            }
        }
        CloseHandle(hProcess);
    }
    return process_name;
}

// Windows keeps handing focus to the shell while the user is between windows.
// Those are not the app a rule should be attached to, so the last real one is
// kept instead.
bool IsTransientShellProcess(const std::wstring& process_name) {
    return process_name == L"explorer.exe" ||
           process_name == L"neokey_config.exe" ||
           process_name == L"searchhost.exe" ||
           process_name == L"startmenuexperiencehost.exe";
}

// Returns true when the remembered app actually changed.
bool RefreshActiveProcessFromForeground() {
    const HWND hwndFg = GetForegroundWindow();
    g_lastForegroundHwnd = hwndFg;
    const std::wstring fg_proc = GetForegroundProcessName(hwndFg);
    if (fg_proc.empty() || IsTransientShellProcess(fg_proc)) {
        return false;
    }
    if (g_lastActiveProcessName == fg_proc) {
        return false;
    }
    g_lastActiveProcessName = fg_proc;
    g_lastActiveProcessPath = GetForegroundProcessPath(hwndFg);
    return true;
}

// Windows says the moment the foreground window changes; the tray does not have
// to keep asking.
//
// The icon used to follow a 200ms timer, which is long enough to see when
// Alt+Tab is held down and released on the third window: the icon still showed
// the application two switches ago. The timer stays as a backstop - a hook can
// fail to install, and a foreground change can be missed while the desktop is
// busy - but it is no longer what the icon waits for.
//
// WINEVENT_OUTOFCONTEXT delivers this on the thread that installed it, through
// its message queue, so the globals below are reached from one thread only.
// Nothing heavy happens here: the work is posted and done in the window
// procedure, because a hook callback that blocks holds up the whole desktop.
HWINEVENTHOOK g_foregroundHook = nullptr;

void CALLBACK ForegroundChangedProc(
    HWINEVENTHOOK /*hook*/, DWORD event, HWND hwnd, LONG object_id,
    LONG child_id, DWORD /*thread*/, DWORD /*time*/) {
    if (event != EVENT_SYSTEM_FOREGROUND || object_id != OBJID_WINDOW ||
        child_id != CHILDID_SELF || hwnd == nullptr) {
        return;
    }
    if (g_hwndTray) {
        PostMessageW(g_hwndTray, WM_USER_FOREGROUND_CHANGED, 0, 0);
    }
}

void ShowGlobalHotkeyConflictBalloon(HWND hwnd, bool vietnamese) {
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    wcscpy_s(nid.szInfoTitle, L"Neokey");
    wcscpy_s(
        nid.szInfo,
        vietnamese
            ? L"Alt+Z đang bị một ứng dụng khác chiếm, nên chỉ bật/tắt được "
              L"trong ô nhập liệu. Hãy tắt phím tắt Alt+Z của ứng dụng đó "
              L"(thường gặp: NVIDIA GeForce Experience)."
            : L"Another app has taken Alt+Z, so it only toggles inside text "
              L"boxes. Turn off that app's Alt+Z shortcut (NVIDIA GeForce "
              L"Experience is the usual one).");
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Free typing switched from the tray menu moved the correction level, and the
// settings window is not open to show it - so the menu says so.
void ShowFreeTypingLevelBalloon(HWND hwnd, bool free_typing_on,
                                CorrectionLevel level, bool vietnamese) {
    const wchar_t* level_name =
        level == CorrectionLevel::Off          ? (vietnamese ? L"Tắt" : L"Off")
        : level == CorrectionLevel::Normal     ? (vietnamese ? L"Bình thường" : L"Normal")
        : level == CorrectionLevel::Advanced   ? (vietnamese ? L"Nâng cao" : L"Advanced")
                                               : (vietnamese ? L"Thử nghiệm" : L"Experimental");
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcscpy_s(nid.szInfoTitle, L"Neokey");
    if (free_typing_on) {
        swprintf_s(nid.szInfo,
                   vietnamese
                       ? L"Gõ tự do đã bật, mức sửa lỗi lên %ls. Tắt gõ tự do "
                         L"thì mức sửa lỗi trở lại như trước."
                       : L"Free typing is on, and the correction level is now "
                         L"%ls. Switching free typing off puts it back.",
                   level_name);
    } else {
        swprintf_s(nid.szInfo,
                   vietnamese
                       ? L"Gõ tự do đã tắt, mức sửa lỗi trở lại %ls."
                       : L"Free typing is off, and the correction level is "
                         L"back to %ls.",
                   level_name);
    }
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Free typing switched on from the tray with Split joined words already on:
// see FreeTypingSplitsJoinedRunsNote.
void ShowFreeTypingSplitterBalloon(HWND hwnd, bool vietnamese) {
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcscpy_s(nid.szInfoTitle, L"Neokey");
    wcsncpy_s(nid.szInfo, FreeTypingSplitsJoinedRunsNote(!vietnamese),
              _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// The other service is the user's to keep or to close, so nothing is done to
// it. This only makes the collision visible: from inside a text box it looks
// exactly like Neokey misbehaving, and that is what gets reported.
std::wstring FindRunningCompetingVietnameseIme() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return L"";
    }
    std::wstring found;
    PROCESSENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            const std::wstring_view shown =
                CompetingVietnameseImeName(entry.szExeFile);
            if (!shown.empty()) {
                found.assign(shown);
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

void ShowCompetingImeBalloon(HWND hwnd, const std::wstring& name,
                             bool vietnamese) {
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    wcscpy_s(nid.szInfoTitle, L"Neokey");
    if (vietnamese) {
        swprintf_s(nid.szInfo,
                   L"%ls đang chạy cùng Neokey. Hai bộ gõ cùng xử lý một phím "
                   L"sẽ làm chữ bị tách rời hoặc mất dấu. Hãy tắt %ls rồi gõ "
                   L"lại.",
                   name.c_str(), name.c_str());
    } else {
        swprintf_s(nid.szInfo,
                   L"%ls is running alongside Neokey. Two input methods "
                   L"answering the same key will split words and drop tone "
                   L"marks. Close %ls and type again.",
                   name.c_str(), name.c_str());
    }
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// ---------------------------------------------------------------------------
// Release check. Asks GitHub, once every couple of days, whether there is a
// newer release than the one in the VERSION file beside this executable, and
// says so in a balloon. Nothing is downloaded and nothing is installed: the
// user is offered the release page and decides.
// ---------------------------------------------------------------------------

// Pulled out of the poll so the check is not attempted on every tick between
// the two-day intervals - the interval itself is kept in the registry, and this
// only decides how often that value is worth reading.
inline constexpr ULONGLONG kUpdateCheckPollIntervalMs = 30ULL * 60ULL * 1000ULL;
inline constexpr DWORD kUpdateCheckTimeoutMs = 15000;
// A release document is a few tens of kilobytes. The cap is here so that an
// answer from something that is not GitHub cannot make this allocate without
// bound.
inline constexpr size_t kMaxReleaseResponseBytes = 256 * 1024;

std::atomic<bool> g_updateCheckRunning{false};
// Set on the UI thread from the message the worker posts, read when the balloon
// is clicked. Only the UI thread touches these.
std::wstring g_offeredReleaseTag;

std::optional<std::wstring> HttpGetLatestReleaseJson() {
    std::wstring agent = L"Neokey/";
    const std::wstring installed = GetInstalledReleaseVersion();
    agent.append(installed.empty() ? L"dev" : installed);

    const HINTERNET session = WinHttpOpen(
        agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        return std::nullopt;
    }
    WinHttpSetTimeouts(session, kUpdateCheckTimeoutMs, kUpdateCheckTimeoutMs,
                       kUpdateCheckTimeoutMs, kUpdateCheckTimeoutMs);

    std::optional<std::wstring> result;
    const HINTERNET connection = WinHttpConnect(
        session, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (connection) {
        std::wstring path = L"/repos/";
        path.append(vn_ime::kReleaseRepositoryOwner);
        path.push_back(L'/');
        path.append(vn_ime::kReleaseRepositoryName);
        path.append(L"/releases/latest");

        const HINTERNET request = WinHttpOpenRequest(
            connection, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE);
        if (request) {
            const wchar_t* headers =
                L"Accept: application/vnd.github+json\r\n"
                L"X-GitHub-Api-Version: 2022-11-28\r\n";
            WinHttpAddRequestHeaders(
                request, headers, static_cast<DWORD>(-1),
                WINHTTP_ADDREQ_FLAG_ADD);
            if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request, nullptr)) {
                DWORD status = 0;
                DWORD status_size = sizeof(status);
                if (WinHttpQueryHeaders(
                        request,
                        WINHTTP_QUERY_STATUS_CODE |
                            WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                        WINHTTP_NO_HEADER_INDEX) &&
                    status == 200) {
                    std::string body;
                    DWORD available = 0;
                    bool truncated = false;
                    while (WinHttpQueryDataAvailable(request, &available) &&
                           available > 0) {
                        if (body.size() + available >
                            kMaxReleaseResponseBytes) {
                            truncated = true;
                            break;
                        }
                        const size_t at = body.size();
                        body.resize(at + available);
                        DWORD read = 0;
                        if (!WinHttpReadData(request, &body[at], available,
                                             &read)) {
                            truncated = true;
                            break;
                        }
                        body.resize(at + read);
                        if (read == 0) {
                            break;
                        }
                    }
                    if (!truncated && !body.empty()) {
                        const int wide = MultiByteToWideChar(
                            CP_UTF8, 0, body.c_str(),
                            static_cast<int>(body.size()), nullptr, 0);
                        if (wide > 0) {
                            std::wstring text(static_cast<size_t>(wide),
                                              L'\0');
                            if (MultiByteToWideChar(
                                    CP_UTF8, 0, body.c_str(),
                                    static_cast<int>(body.size()),
                                    text.data(), wide) == wide) {
                                result = std::move(text);
                            }
                        }
                    }
                    SecureZeroMemory(body.data(), body.size());
                }
            }
            WinHttpCloseHandle(request);
        }
        WinHttpCloseHandle(connection);
    }
    WinHttpCloseHandle(session);
    return result;
}

void ShowUpdateAvailableBalloon(HWND hwnd, const std::wstring& version,
                                bool vietnamese) {
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcscpy_s(nid.szInfoTitle, L"Neokey");
    const std::wstring shown = vn_ime::FormatReleaseVersionForDisplay(version);
    if (vietnamese) {
        swprintf_s(nid.szInfo,
                   L"Đã có %ls. Bấm vào đây để xem bản mới.",
                   shown.c_str());
    } else {
        swprintf_s(nid.szInfo,
                   L"%ls is available. Click here to see what is new.",
                   shown.c_str());
    }
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Two ways out and they are both final for this version: the page opens, or it
// is passed over. Closing the dialog instead records nothing, so a release
// dismissed by accident comes back at the next check rather than never.
void OfferReleaseToUser(HWND owner, const std::wstring& version,
                        bool vietnamese) {
    if (!vn_ime::IsSafeReleaseTag(version)) {
        return;
    }
    const std::wstring shown =
        vn_ime::FormatReleaseVersionForDisplay(version);
    const std::wstring heading = vietnamese
        ? L"Đã có Neokey " + shown
        : L"Neokey " + shown + L" is available";
    const std::wstring installed = GetInstalledReleaseVersion();
    const std::wstring body = vietnamese
        ? L"Bản đang dùng là " + (installed.empty() ? L"không rõ" : installed) +
              L". Trang release có ghi những gì đã thay đổi và có tệp cài đặt."
        : L"This copy is " + (installed.empty() ? L"unknown" : installed) +
              L". The release page lists what changed and has the installer.";

    TASKDIALOGCONFIG config = { 0 };
    config.cbSize = sizeof(config);
    // No owner and no relative positioning. The tray window is hidden, so it is
    // neither something to centre on nor something a user could bring forward
    // if the dialog ended up behind it.
    (void)owner;
    config.hwndParent = nullptr;
    config.hInstance = GetModuleHandleW(nullptr);
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
    config.pszWindowTitle = L"Neokey";
    config.pszMainIcon = TD_INFORMATION_ICON;
    config.pszMainInstruction = heading.c_str();
    config.pszContent = body.c_str();

    const TASKDIALOG_BUTTON buttons[] = {
        {IDYES, vietnamese ? L"Mở trang release" : L"Open the release page"},
        {IDNO, vietnamese ? L"Bỏ qua" : L"Skip this one"},
    };
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = IDYES;

    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&config, &pressed, nullptr, nullptr))) {
        return;
    }
    if (pressed == IDYES) {
        const std::wstring url = vn_ime::BuildReleasePageUrl(version);
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr,
                      SW_SHOWNORMAL);
        vn_ime::WriteUpdateCheckAnnouncedVersion(version);
    } else if (pressed == IDNO) {
        vn_ime::WriteUpdateCheckAnnouncedVersion(version);
    }
}

DWORD WINAPI UpdateCheckThreadProc(LPVOID lpParam) {
    HWND hwnd = reinterpret_cast<HWND>(lpParam);

    // Stamped before the request, not after it. A machine with no network must
    // wait out the same interval as one that answered, or it asks again on
    // every poll for as long as it stays offline.
    FILETIME now = {};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER stamp = {};
    stamp.LowPart = now.dwLowDateTime;
    stamp.HighPart = now.dwHighDateTime;
    vn_ime::WriteUpdateCheckLastAttempt(stamp.QuadPart);

    const auto json = HttpGetLatestReleaseJson();
    if (json.has_value()) {
        const auto tag =
            vn_ime::ExtractJsonStringField(*json, L"tag_name");
        if (tag.has_value() &&
            vn_ime::ShouldAnnounceRelease(
                GetInstalledReleaseVersion(), *tag,
                vn_ime::ReadUpdateCheckAnnouncedVersion())) {
            // Handed over as an allocation the window owns: the worker is
            // about to end, and the string must outlive it.
            auto* offered = new (std::nothrow) std::wstring(*tag);
            if (offered && !PostMessageW(hwnd, WM_USER_UPDATE_AVAILABLE, 0,
                                        reinterpret_cast<LPARAM>(offered))) {
                delete offered;
            }
        }
    }

    g_updateCheckRunning = false;
    return 0;
}

void MaybeStartUpdateCheck(HWND hwnd, const IMEConfig& config) {
    FILETIME now = {};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER stamp = {};
    stamp.LowPart = now.dwLowDateTime;
    stamp.HighPart = now.dwHighDateTime;

    if (!vn_ime::ShouldAttemptUpdateCheck(
            config.enable_update_check, vn_ime::ReadUpdateCheckLastAttempt(),
            stamp.QuadPart, vn_ime::kUpdateCheckIntervalTicks)) {
        return;
    }
    bool expected = false;
    if (!g_updateCheckRunning.compare_exchange_strong(expected, true)) {
        return;
    }
    const HANDLE thread =
        CreateThread(nullptr, 0, UpdateCheckThreadProc, hwnd, 0, nullptr);
    if (thread) {
        CloseHandle(thread);
    } else {
        g_updateCheckRunning = false;
    }
}

// Claims Alt+Z for the whole desktop when that is the chosen hotkey. The system
// swallows the key before it reaches the foreground window, which is both why
// this works outside text boxes and why the DLL's own Alt+Z path cannot fire at
// the same time. Ctrl+Shift is left alone: Windows will not register a
// modifier-only combination.
void UpdateGlobalHotkeyRegistration(HWND hwnd, const IMEConfig& config) {
    if (!hwnd) {
        return;
    }
    const bool alt_z_selected =
        config.hotkey_mode == static_cast<DWORD>(HotkeyMode::AltZ);
    const GlobalHotkeyPlan plan =
        g_globalHotkeyState.Evaluate(alt_z_selected, GetTickCount());
    if (plan.unregister_now) {
        UnregisterHotKey(hwnd, kGlobalHotkeyId);
    }
    if (!plan.register_now) {
        return;
    }
    const BOOL registered = RegisterHotKey(
        hwnd, kGlobalHotkeyId, MOD_ALT | MOD_NOREPEAT, 'Z');
    if (g_globalHotkeyState.OnRegisterResult(
            registered != FALSE, GetTickCount())) {
        ShowGlobalHotkeyConflictBalloon(hwnd, config.typing_mode == 0);
    }
}

void UpdateGlobalHotkeyRegistration(HWND hwnd) {
    UpdateGlobalHotkeyRegistration(hwnd, LoadConfigFromRegistry());
}

int GetSystemMetricsForDpiCompat(int index, UINT dpi) noexcept {
    using GetSystemMetricsForDpiFn = int(WINAPI*)(int, UINT);
    static const auto get_system_metrics_for_dpi = []() noexcept {
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        return user32
            ? reinterpret_cast<GetSystemMetricsForDpiFn>(
                  GetProcAddress(user32, "GetSystemMetricsForDpi"))
            : nullptr;
    }();
    if (get_system_metrics_for_dpi && dpi != 0) {
        return get_system_metrics_for_dpi(index, dpi);
    }

    const int metric = GetSystemMetrics(index);
    return dpi == 0 ? metric : MulDiv(metric, static_cast<int>(dpi), 96);
}

HICON LoadIconResourceForSize(UINT resource_id, int size) noexcept {
    if (size <= 0) {
        return nullptr;
    }
    return reinterpret_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(resource_id), IMAGE_ICON,
        size, size, LR_DEFAULTCOLOR));
}

// The taskbar follows SystemUsesLightTheme, which is a different setting from
// the AppsUseLightTheme that decides how this program's own windows look. A user
// can run light apps on a dark taskbar, and reading the wrong one puts a dark
// mark on a dark strip - the fault this whole path exists to fix.
bool TaskbarUsesLightTheme() noexcept {
    return ReadPersonalizeDword(L"SystemUsesLightTheme", 1) != 0;
}

// Turns the coverage tray_glyph.hpp produces into an icon.
//
// The colour channels are left straight, not premultiplied by alpha. That is
// the opposite of the usual convention for a 32-bit DIB, and it is not a guess:
// drawing the icon both ways onto a known background and comparing against the
// composite the coverage predicts gives a worst channel error of 1 for straight
// and 64 for premultiplied. Premultiplying here would have DrawIconEx multiply
// a second time, and every antialiased edge would come out with a dark fringe.
HICON CreateTrayGlyphIcon(vn_ime::tray::Glyph glyph, int size, bool light_taskbar) noexcept {
    if (size <= 0) {
        return nullptr;
    }

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    // Negative height asks for a top-down bitmap, so row 0 of the coverage is
    // row 0 of the icon rather than its last row.
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP colour = CreateDIBSection(
        nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!colour || !bits) {
        if (colour) {
            DeleteObject(colour);
        }
        return nullptr;
    }

    const std::vector<unsigned char> coverage =
        vn_ime::tray::RenderGlyphCoverage(glyph, size);
    const vn_ime::tray::Rgb ink = vn_ime::tray::GlyphInk(glyph, light_taskbar);
    auto* pixels = static_cast<unsigned char*>(bits);
    for (size_t i = 0; i < coverage.size(); ++i) {
        pixels[i * 4 + 0] = ink.b;
        pixels[i * 4 + 1] = ink.g;
        pixels[i * 4 + 2] = ink.r;
        pixels[i * 4 + 3] = coverage[i];
    }

    // An all-zero mask leaves every pixel opaque as far as the mask is
    // concerned, which hands the whole decision to the alpha channel above.
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    if (!mask) {
        DeleteObject(colour);
        return nullptr;
    }

    ICONINFO icon_info = {};
    icon_info.fIcon = TRUE;
    icon_info.hbmColor = colour;
    icon_info.hbmMask = mask;
    HICON icon = CreateIconIndirect(&icon_info);
    DeleteObject(colour);
    DeleteObject(mask);
    return icon;
}

void NotifyShellExecutableIconChanged() noexcept {
    std::wstring executable_path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(
        nullptr, executable_path.data(),
        static_cast<DWORD>(executable_path.size()));
    if (length == 0 || length >= executable_path.size()) {
        return;
    }
    executable_path.resize(length);
    SHChangeNotify(
        SHCNE_UPDATEITEM, SHCNF_PATHW | SHCNF_FLUSH,
        executable_path.c_str(), nullptr);
}

void UpdateDialogIcon(HWND hwndDlg, UINT dpi = 0) {
    if (!hwndDlg) return;

    if (dpi == 0) {
        dpi = GetWindowDpiCompat(hwndDlg);
    }
    int sizeBig = GetSystemMetricsForDpiCompat(SM_CXICON, dpi);
    if (sizeBig <= 0) sizeBig = 32;
    int sizeSmall = GetSystemMetricsForDpiCompat(SM_CXSMICON, dpi);
    if (sizeSmall <= 0) sizeSmall = 16;

    if (HICON icon = LoadIconResourceForSize(IDI_APP_ICON, sizeBig)) {
        SendMessageW(
            hwndDlg, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        if (g_hDlgIconBig) {
            DestroyIcon(g_hDlgIconBig);
        }
        g_hDlgIconBig = icon;
    }
    if (HICON icon = LoadIconResourceForSize(IDI_APP_ICON, sizeSmall)) {
        SendMessageW(
            hwndDlg, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        if (g_hDlgIconSmall) {
            DestroyIcon(g_hDlgIconSmall);
        }
        g_hDlgIconSmall = icon;
    }
}

// Where this program is running from, and what its file looked like when it
// started. Both are read once: the path cannot change, and the stamp is the
// thing an update moves.
const std::wstring& OwnExecutablePath() {
    static const std::wstring path = [] {
        wchar_t buffer[MAX_PATH]{};
        const DWORD length =
            GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
        return std::wstring(buffer, length);
    }();
    return path;
}

BinaryStamp ReadBinaryStamp(const std::wstring& path) {
    BinaryStamp stamp;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (path.empty() ||
        !GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return stamp;
    }
    stamp.write_time =
        (static_cast<unsigned long long>(data.ftLastWriteTime.dwHighDateTime) << 32) |
        data.ftLastWriteTime.dwLowDateTime;
    stamp.size =
        (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) |
        data.nFileSizeLow;
    return stamp;
}

// Starts the newly installed build and lets this one go. The replacement is
// launched the same way the installer launches it, so it comes back to the tray
// rather than opening a window nobody asked for.
void RestartIntoUpdatedBuild(HWND hwnd) {
    const std::wstring& path = OwnExecutablePath();
    if (path.empty()) {
        return;
    }
    std::wstring command = L"\"" + path + L"\" -silent";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, FALSE,
                        0, nullptr, nullptr, &si, &pi)) {
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    // The icon goes with this process; removing it here keeps the notification
    // area from holding a dead one beside the new program's.
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    PostQuitMessage(0);
}

// Both marks, drawn for the taskbar as it is right now. Called at startup and
// again whenever the thing it depends on moves: the taskbar's theme, its DPI, or
// Explorer restarting underneath it. Returns whether the icons actually changed,
// so a caller can skip pushing an identical icon at the shell.
bool RebuildTrayGlyphIcons() {
    const HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    const UINT taskbar_dpi = GetWindowDpiCompat(taskbar);
    int size = GetSystemMetricsForDpiCompat(SM_CXSMICON, taskbar_dpi);
    if (size <= 0) {
        size = 16;
    }
    const bool light = TaskbarUsesLightTheme();

    static int built_size = 0;
    static bool built_light = false;
    if (g_hIconV && g_hIconE && built_size == size && built_light == light) {
        return false;
    }

    HICON vietnamese =
        CreateTrayGlyphIcon(vn_ime::tray::Glyph::Vietnamese, size, light);
    HICON english =
        CreateTrayGlyphIcon(vn_ime::tray::Glyph::English, size, light);
    if (!vietnamese || !english) {
        // Keeping the pair that is already showing beats replacing half of it.
        if (g_hIconV && g_hIconE) {
            if (vietnamese) {
                DestroyIcon(vietnamese);
            }
            if (english) {
                DestroyIcon(english);
            }
            return false;
        }
        // Nothing is showing yet, so the shipped icons stand in. They are the
        // wrong colour for a dark taskbar, which is the whole reason this draws
        // its own - but a mark that is hard to read still beats a blank square
        // with a menu hidden behind it.
        if (!vietnamese) {
            vietnamese = LoadIconResourceForSize(IDI_TRAY_V_ICON, size);
        }
        if (!english) {
            english = LoadIconResourceForSize(IDI_TRAY_E_ICON, size);
        }
        if (!vietnamese || !english) {
            if (vietnamese) {
                DestroyIcon(vietnamese);
            }
            if (english) {
                DestroyIcon(english);
            }
            return false;
        }
    }

    if (g_hIconV) {
        DestroyIcon(g_hIconV);
    }
    if (g_hIconE) {
        DestroyIcon(g_hIconE);
    }
    g_hIconV = vietnamese;
    g_hIconE = english;
    built_size = size;
    built_light = light;
    return true;
}

// Explorer broadcasts this when it restarts and rebuilds the notification
// area. Every icon that was in it is gone by then and has to be put back.
UINT TaskbarCreatedMessage() {
    static const UINT id = RegisterWindowMessageW(L"TaskbarCreated");
    return id;
}

// Puts the icon into the notification area. Runs at startup and again after
// every Explorer restart, so the two paths cannot drift apart.
void AddTrayIcon(HWND hwnd) {
    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = WM_TRAYICON_MSG;
    nid.hIcon = g_hIconV ? g_hIconV : g_hIconE;
    wcsncpy_s(nid.szTip, GetTrayTooltip().c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid);

    // Version 3 and nothing higher, deliberately. It is what makes the shell
    // report that a balloon was clicked - without it there is no such message
    // and the release notice would have nowhere to lead. Version 4 would also
    // do that, and would move the mouse message from lParam into the low word
    // alongside the icon id, which is not how the click handling below reads
    // it.
    NOTIFYICONDATAW version_request = { 0 };
    version_request.cbSize = sizeof(NOTIFYICONDATAW);
    version_request.hWnd = hwnd;
    version_request.uID = IDI_TRAY_ICON;
    version_request.uVersion = NOTIFYICON_VERSION;
    Shell_NotifyIconW(NIM_SETVERSION, &version_request);
}

void UpdateTrayIcon(HWND hwnd) {
    IMEConfig config = LoadConfigFromRegistry();
    const ResolvedAppInputProfile effective = ResolveTrayAppInputProfile(config);
    HICON hIcon = effective.enabled ? g_hIconV : g_hIconE;

    NOTIFYICONDATAW nid = { 0 };
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = IDI_TRAY_ICON;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = WM_TRAYICON_MSG;
    nid.hIcon = hIcon;
    wcsncpy_s(nid.szTip, GetTrayTooltip().c_str(), _TRUNCATE);

    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

DWORD WINAPI TrayRegistryWatchThreadProc(LPVOID lpParam) {
    HWND hwnd = reinterpret_cast<HWND>(lpParam);
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return 0;
    }

    HANDLE waitHandles[2] = { g_registryWatchShutdownEvent, g_registryWatchEvent };

    while (true) {
        LONG status = RegNotifyChangeKeyValue(hKey, FALSE, REG_NOTIFY_CHANGE_LAST_SET, g_registryWatchEvent, TRUE);
        if (status != ERROR_SUCCESS) {
            break;
        }

        DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
        if (waitResult == WAIT_OBJECT_0) {
            break;
        } else if (waitResult == WAIT_OBJECT_0 + 1) {
            PostMessageW(hwnd, WM_USER_CONFIG_CHANGED, 0, 0);
        } else {
            break;
        }
    }

    if (hKey) {
        RegCloseKey(hKey);
    }
    return 0;
}

constexpr std::array<std::pair<int, DWORD>, 5> kFuzzyInputOptionControls{{
    {IDC_CHECK_FUZZY_L_N, FUZZY_INPUT_FLAG_L_N},
    {IDC_CHECK_FUZZY_TR_CH, FUZZY_INPUT_FLAG_TR_CH},
    {IDC_CHECK_FUZZY_S_X, FUZZY_INPUT_FLAG_S_X},
    {IDC_CHECK_FUZZY_R_D_GI, FUZZY_INPUT_FLAG_R_D_GI},
    {IDC_CHECK_FUZZY_HOI_NGA, FUZZY_INPUT_FLAG_HOI_NGA},
}};

void SetFuzzyInputOptionChecks(HWND hwndDlg, DWORD flags) {
    flags = NormalizeFuzzyInputFlags(flags);
    for (const auto& [control_id, flag] : kFuzzyInputOptionControls) {
        CheckDlgButton(
            hwndDlg, control_id,
            (flags & flag) != 0 ? BST_CHECKED : BST_UNCHECKED);
    }
}

DWORD ReadFuzzyInputOptionChecks(HWND hwndDlg) noexcept {
    DWORD flags = 0;
    for (const auto& [control_id, flag] : kFuzzyInputOptionControls) {
        if (IsDlgButtonChecked(hwndDlg, control_id) == BST_CHECKED) {
            flags |= flag;
        }
    }
    return NormalizeFuzzyInputFlags(flags);
}

void TranslateFuzzyInputDialog(HWND hwndDlg, bool english) {
    if (english) {
        SetWindowTextW(hwndDlg, L"Configure Fuzzy Input");
        SetDlgItemTextW(
            hwndDlg, IDC_STATIC_FUZZY_INPUT_DESC,
            L"Choose the regional pronunciation differences you commonly type.");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_L_N, L"Mix up L and N");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_TR_CH, L"Mix up Tr and Ch");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_S_X, L"Mix up S and X");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_R_D_GI, L"Mix up R, D, and Gi");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_HOI_NGA, L"Mix up Hỏi and Ngã tones");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_FUZZY_CLEAR_ALL, L"Clear all");
        SetDlgItemTextW(hwndDlg, IDOK, L"OK");
        SetDlgItemTextW(hwndDlg, IDCANCEL, L"Cancel");
    } else {
        SetWindowTextW(hwndDlg, L"Cấu hình Gõ Phương Ngữ");
        SetDlgItemTextW(
            hwndDlg, IDC_STATIC_FUZZY_INPUT_DESC,
            L"Chọn những lỗi phát âm vùng miền bạn thường gõ lẫn.");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_L_N, L"Lẫn lộn L và N");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_TR_CH, L"Lẫn lộn Tr và Ch");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_S_X, L"Lẫn lộn S và X");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_R_D_GI, L"Lẫn lộn R, D và Gi");
        SetDlgItemTextW(hwndDlg, IDC_CHECK_FUZZY_HOI_NGA, L"Lẫn lộn dấu Hỏi và Ngã");
        SetDlgItemTextW(hwndDlg, IDC_BUTTON_FUZZY_CLEAR_ALL, L"Tắt tất cả");
        SetDlgItemTextW(hwndDlg, IDOK, L"OK");
        SetDlgItemTextW(hwndDlg, IDCANCEL, L"Hủy bỏ");
    }
}

INT_PTR CALLBACK FuzzyInputDialogProc(
    HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    INT_PTR modern_result = FALSE;
    if (TryHandleModernDialogMessage(
            hwndDlg, uMsg, wParam, lParam, false, modern_result)) {
        return modern_result;
    }
    switch (uMsg) {
        case WM_INITDIALOG: {
            auto* state = reinterpret_cast<FuzzyInputDialogState*>(lParam);
            if (!state) {
                EndDialog(hwndDlg, IDCANCEL);
                return TRUE;
            }
            state->flags = NormalizeFuzzyInputFlags(state->flags);
            SetWindowLongPtrW(
                hwndDlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            SetFuzzyInputOptionChecks(hwndDlg, state->flags);
            TranslateFuzzyInputDialog(hwndDlg, state->english);
            RefreshModernDialogStyle(hwndDlg, false);
            return TRUE;
        }
        case WM_COMMAND: {
            const WORD control_id = LOWORD(wParam);
            if (control_id == IDC_BUTTON_FUZZY_CLEAR_ALL &&
                HIWORD(wParam) == BN_CLICKED) {
                SetFuzzyInputOptionChecks(hwndDlg, 0);
                return TRUE;
            }
            if (control_id == IDOK) {
                if (auto* state = reinterpret_cast<FuzzyInputDialogState*>(
                        GetWindowLongPtrW(hwndDlg, GWLP_USERDATA))) {
                    state->flags = ReadFuzzyInputOptionChecks(hwndDlg);
                }
                EndDialog(hwndDlg, IDOK);
                return TRUE;
            }
            if (control_id == IDCANCEL) {
                EndDialog(hwndDlg, IDCANCEL);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            EndDialog(hwndDlg, IDCANCEL);
            return TRUE;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwndDlg, GWLP_USERDATA, 0);
            break;
    }
    return FALSE;
}

bool ConfigurePendingFuzzyInput(HWND hwndDlg) {
    MainFuzzyInputState* state = GetMainFuzzyInputState(hwndDlg);
    if (!state) {
        return false;
    }
    FuzzyInputDialogState dialog_state{
        NormalizeFuzzyInputFlags(state->pending_flags),
        IsMainDialogEnglish(hwndDlg)};
    const INT_PTR result = DialogBoxParamW(
        GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDD_FUZZY_INPUT_DIALOG), hwndDlg,
        FuzzyInputDialogProc,
        reinterpret_cast<LPARAM>(&dialog_state));
    if (result != IDOK) {
        return false;
    }
    state->pending_flags = NormalizeFuzzyInputFlags(dialog_state.flags);
    if (state->pending_flags == 0) {
        CheckDlgButton(
            hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT, BST_UNCHECKED);
    }
    UpdateFuzzyInputStatus(hwndDlg);
    return true;
}

// The sign-in screen box shows what Windows does, not a stored choice, so a
// change is carried out here - with Windows' own Copy settings, as
// Administrator - and the box then shows what came of it. False keeps the
// dialog open, so a failure is read before the window goes.
bool ApplySignInScreenChoice(HWND dialog) {
    const bool wanted = IsDlgButtonChecked(dialog, IDC_CHECK_SIGN_IN_SCREEN) == BST_CHECKED;
    if (wanted == setup::SignInScreenUsesNeokey()) {
        return true;
    }
    const bool vietnamese = setup::UserPrefersVietnamese();
    if (wanted) {
        TASKDIALOG_BUTTON buttons[] = {
            {IDOK, vietnamese ? L"Tiếp tục" : L"Continue"},
        };
        const std::wstring content = setup::DescribeSignInScreenCopy(vietnamese);
        TASKDIALOGCONFIG confirm{};
        confirm.cbSize = sizeof(confirm);
        confirm.hwndParent = dialog;
        confirm.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
        confirm.dwCommonButtons = TDCBF_CANCEL_BUTTON;
        confirm.pszWindowTitle = L"Neokey";
        confirm.pszMainIcon = TD_SHIELD_ICON;
        confirm.pszMainInstruction = vietnamese ? L"Dùng Neokey ở màn hình đăng nhập và khóa máy?"
                                                : L"Use Neokey on the sign-in and lock screen?";
        confirm.pszContent = content.c_str();
        confirm.cButtons = static_cast<UINT>(std::size(buttons));
        confirm.pButtons = buttons;
        int pressed = 0;
        if (FAILED(TaskDialogIndirect(&confirm, &pressed, nullptr, nullptr)) || pressed != IDOK) {
            CheckDlgButton(dialog, IDC_CHECK_SIGN_IN_SCREEN, BST_UNCHECKED);
            return true;
        }
    }
    std::wstring message;
    const bool applied = setup::RequestSignInScreen(wanted, message);
    CheckDlgButton(dialog, IDC_CHECK_SIGN_IN_SCREEN,
                   setup::SignInScreenUsesNeokey() ? BST_CHECKED : BST_UNCHECKED);
    if (!applied) {
        MessageBoxW(dialog, message.c_str(), L"Neokey", MB_OK | MB_ICONWARNING);
    }
    return applied;
}

// The keyboard box, the same way: the substitute layout is part of Neokey's
// profile, so a change registers Neokey again as Administrator, and the box
// then shows what this user is on.
bool ApplyKeyboardLayoutChoice(HWND dialog) {
    const WORD wanted = SelectedKeyboardLayout(dialog);
    const WORD current = setup::CurrentKeyboardLayout();
    if (wanted == current) {
        return true;
    }
    const KeyboardLayoutChoice* choice = FindKeyboardLayoutChoice(wanted);
    if (choice == nullptr) {
        SelectKeyboardLayout(dialog, current);
        return true;
    }
    const bool vietnamese = setup::UserPrefersVietnamese();
    const std::wstring name(vietnamese ? choice->name_vi : choice->name_en);
    TASKDIALOG_BUTTON buttons[] = {
        {IDOK, vietnamese ? L"Tiếp tục" : L"Continue"},
    };
    const std::wstring instruction =
        (vietnamese ? L"Gõ Neokey trên bàn phím " : L"Type with Neokey on a ") + name +
        (vietnamese ? L"?" : L" keyboard?");
    const wchar_t* content =
        vietnamese
            ? L"Neokey sẽ đăng ký lại với Windows trên bố cục này, nên cần quyền quản trị. "
              L"Telex và VNI đọc chữ in trên phím, nên trên AZERTY phím A gõ ra a. "
              L"Ứng dụng đang mở mà vẫn gõ theo bố cục cũ thì mở lại ứng dụng đó."
            : L"Neokey registers with Windows again over this layout, which needs Administrator permission. "
              L"Telex and VNI read the letter printed on the key, so on AZERTY the A key types a. "
              L"An app that was already open and still types the old layout picks up the new one when it is reopened.";
    TASKDIALOGCONFIG confirm{};
    confirm.cbSize = sizeof(confirm);
    confirm.hwndParent = dialog;
    confirm.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    confirm.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    confirm.pszWindowTitle = L"Neokey";
    confirm.pszMainIcon = TD_SHIELD_ICON;
    confirm.pszMainInstruction = instruction.c_str();
    confirm.pszContent = content;
    confirm.cButtons = static_cast<UINT>(std::size(buttons));
    confirm.pButtons = buttons;
    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&confirm, &pressed, nullptr, nullptr)) || pressed != IDOK) {
        SelectKeyboardLayout(dialog, current);
        return true;
    }
    std::wstring message;
    const bool applied = setup::RequestKeyboardLayout(wanted, message);
    SelectKeyboardLayout(dialog, setup::CurrentKeyboardLayout());
    if (!applied) {
        MessageBoxW(dialog, message.c_str(), L"Neokey", MB_OK | MB_ICONWARNING);
    }
    return applied;
}

INT_PTR CALLBACK DialogProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    INT_PTR modern_result = FALSE;
    if (TryHandleModernDialogMessage(
            hwndDlg, uMsg, wParam, lParam, true, modern_result)) {
        return modern_result;
    }
    switch (uMsg) {
        case WM_INITDIALOG: {
            g_hwndDlg = hwndDlg;
            HideSurfaceLayoutMarkers(hwndDlg);
            InstallAccentToggleButtons(hwndDlg);
            InstallStableActionButtons(hwndDlg);

            // Load current config
            IMEConfig config = LoadConfigFromRegistry();
            auto* fuzzy_state = new (std::nothrow) MainFuzzyInputState{
                NormalizeFuzzyInputFlags(config.fuzzy_input_flags)};
            SetWindowLongPtrW(
                hwndDlg, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(fuzzy_state));

            // Set layout selection
            if (config.input_method == core::InputMethod::Telex) {
                CheckRadioButton(hwndDlg, IDC_RADIO_TELEX, IDC_RADIO_VNI, IDC_RADIO_TELEX);
            } else if (config.input_method == core::InputMethod::SimpleTelex) {
                CheckRadioButton(hwndDlg, IDC_RADIO_TELEX, IDC_RADIO_VNI, IDC_RADIO_SIMPLE_TELEX);
            } else if (config.input_method == core::InputMethod::VNI) {
                CheckRadioButton(hwndDlg, IDC_RADIO_TELEX, IDC_RADIO_VNI, IDC_RADIO_VNI);
            }

            // Set checks
            CheckDlgButton(hwndDlg, IDC_CHECK_ENABLE_LOG, config.enable_log ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_ENABLE_SHORTHAND, config.enable_shorthand ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_SMART_CONTEXT_PROTECTION,
                config.enable_smart_context_protection
                    ? BST_CHECKED
                    : BST_UNCHECKED);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT,
                IsFuzzyInputEffectivelyEnabled(
                    config.enable_fuzzy_input, config.fuzzy_input_flags)
                    ? BST_CHECKED
                    : BST_UNCHECKED);
            if (!fuzzy_state) {
                EnableWindow(
                    GetDlgItem(hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT), FALSE);
                EnableWindow(
                    GetDlgItem(hwndDlg, IDC_BUTTON_FUZZY_INPUT_CONFIG), FALSE);
            }
            CheckDlgButton(hwndDlg, IDC_CHECK_SMART_UNDO, config.enable_smart_undo ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION,
                config.enable_auto_word_segmentation
                    ? BST_CHECKED
                    : BST_UNCHECKED);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_AUTO_SYNTHETIC_FALLBACK,
                config.enable_auto_synthetic_fallback
                    ? BST_CHECKED
                    : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_AUTO_CAPITALIZE, config.enable_auto_capitalize ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_VNI_NUMPAD,
                           config.enable_vni_numpad ? BST_CHECKED
                                                    : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_NEW_STYLE_TONE,
                           config.new_style_tone_placement ? BST_CHECKED
                                                           : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_QUICK_TELEX,
                           config.enable_quick_telex ? BST_CHECKED
                                                     : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_ENGLISH_RESTORE_HOTKEY,
                           config.enable_english_restore_hotkey
                               ? BST_CHECKED
                               : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_STRIP_MARKS_ON_BACKSPACE,
                           config.strip_marks_on_backspace
                               ? BST_CHECKED
                               : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_DISABLE_WIN_LAYOUT_HOTKEY,
                           config.disable_windows_layout_hotkey
                               ? BST_CHECKED
                               : BST_UNCHECKED);
            CheckDlgButton(hwndDlg, IDC_CHECK_FREE_TYPING,
                           config.enable_free_typing ? BST_CHECKED : BST_UNCHECKED);
            g_dialogLevelBeforeFreeTyping =
                config.correction_level_before_free_typing;
            CheckDlgButton(hwndDlg, IDC_CHECK_UNDERSCORE_SEPARATOR,
                           config.underscore_as_separator ? BST_CHECKED : BST_UNCHECKED);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_ENABLE_APP_PROFILES,
                config.enable_app_input_profiles
                    ? BST_CHECKED
                    : BST_UNCHECKED);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_AUTO_APP_PROFILES,
                config.enable_auto_app_input_profiles
                    ? BST_CHECKED
                    : BST_UNCHECKED);
            // Set hotkey checks
            if (config.hotkey_mode == 0) {
                CheckRadioButton(hwndDlg, IDC_RADIO_HOTKEY_CTRL_SHIFT, IDC_RADIO_HOTKEY_ALT_Z, IDC_RADIO_HOTKEY_CTRL_SHIFT);
            } else {
                CheckRadioButton(hwndDlg, IDC_RADIO_HOTKEY_CTRL_SHIFT, IDC_RADIO_HOTKEY_ALT_Z, IDC_RADIO_HOTKEY_ALT_Z);
            }

            UpdateDialogIcon(hwndDlg);

            // Translate dialog UI based on loaded typing_mode
            TranslateDialog(hwndDlg, config.typing_mode);
            ShowConfigPage(hwndDlg, 1);
            UpdateVniNumpadAvailability(hwndDlg);
            HWND hwndCombo = GetDlgItem(hwndDlg, IDC_COMBO_CORRECTION_LEVEL);
            SendMessageW(hwndCombo, CB_SETCURSEL, static_cast<WPARAM>(CorrectionLevelToConfigIndex(config.auto_correct_level)), 0);
            HWND hwndEnglishCombo = GetDlgItem(hwndDlg, IDC_COMBO_ENGLISH_PROTECTION);
            SendMessageW(hwndEnglishCombo, CB_SETCURSEL, static_cast<WPARAM>(EnglishProtectionLevelToConfigIndex(config.english_protection_level)), 0);
            SendDlgItemMessageW(
                hwndDlg, IDC_COMBO_AUTO_START, CB_SETCURSEL,
                config.enable_auto_start ? 1 : 0, 0);
            SendDlgItemMessageW(
                hwndDlg, IDC_COMBO_LANGUAGE, CB_SETCURSEL,
                config.typing_mode == 0 ? 0 : 1, 0);
            CheckDlgButton(
                hwndDlg, IDC_CHECK_SIGN_IN_SCREEN,
                setup::SignInScreenUsesNeokey() ? BST_CHECKED : BST_UNCHECKED);
            SelectKeyboardLayout(hwndDlg, setup::CurrentKeyboardLayout());

            std::wstring versionText = GetConfigAppVersionText();
            if (config.typing_mode == 0 &&
                versionText.starts_with(L"Version:")) {
                versionText.replace(0, 8, L"Phiên bản:");
            }
            SetDlgItemTextW(hwndDlg, IDC_STATIC_VERSION, versionText.c_str());
            RefreshModernDialogStyle(hwndDlg, true);
            FitMainDialogToWorkArea(hwndDlg);
            return TRUE;
        }
        case WM_DPICHANGED:
            UpdateDialogIcon(hwndDlg, HIWORD(wParam));
            return FALSE;
        case WM_VSCROLL: {
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_ALL;
            GetScrollInfo(hwndDlg, SB_VERT, &info);
            int next = g_mainDialogLayout.scroll_offset;
            const int line = MulDiv(
                24, static_cast<int>(GetWindowDpiCompat(hwndDlg)), 96);
            switch (LOWORD(wParam)) {
                case SB_LINEUP: next -= line; break;
                case SB_LINEDOWN: next += line; break;
                case SB_PAGEUP: next -= (std::max)(line, info.nPage > 0 ? static_cast<int>(info.nPage) : line); break;
                case SB_PAGEDOWN: next += (std::max)(line, info.nPage > 0 ? static_cast<int>(info.nPage) : line); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: next = info.nTrackPos; break;
                case SB_TOP: next = 0; break;
                case SB_BOTTOM: next = g_mainDialogLayout.max_scroll; break;
                default: return TRUE;
            }
            ScrollMainDialog(hwndDlg, next);
            return TRUE;
        }
        case WM_MOUSEWHEEL: {
            const int line = MulDiv(
                48, static_cast<int>(GetWindowDpiCompat(hwndDlg)), 96);
            const int wheel_delta = static_cast<short>(HIWORD(wParam));
            const int direction = wheel_delta > 0 ? -1 : 1;
            ScrollMainDialog(
                hwndDlg, g_mainDialogLayout.scroll_offset + direction * line);
            return TRUE;
        }
        case WM_SIZE:
            if (g_mainDialogLayout.hwnd == hwndDlg) {
                ApplyMainDialogViewport(hwndDlg);
                return TRUE;
            }
            break;
        case WM_COMMAND: {
            WORD controlId = LOWORD(wParam);
            if (controlId == IDOK) {
                IMEConfig config = ReadConfigFromDialog(hwndDlg);
                if (!SaveConfigWithFeedback(hwndDlg, config)) {
                    return TRUE;
                }
                if (!ApplySignInScreenChoice(hwndDlg)) {
                    return TRUE;
                }
                if (!ApplyKeyboardLayoutChoice(hwndDlg)) {
                    return TRUE;
                }

                EndDialog(hwndDlg, IDOK);
                g_isDialogActive = false;
                g_hwndDlg = nullptr;
                return TRUE;
            } else if (controlId == IDCANCEL) {
                EndDialog(hwndDlg, IDCANCEL);
                g_isDialogActive = false;
                g_hwndDlg = nullptr;
                return TRUE;
            } else if (controlId == IDAPPLY) {
                IMEConfig config = ReadConfigFromDialog(hwndDlg);
                if (SaveConfigWithFeedback(hwndDlg, config)) {
                    ApplySignInScreenChoice(hwndDlg);
                    ApplyKeyboardLayoutChoice(hwndDlg);
                }
                return TRUE;
            } else if (controlId == IDC_CHECK_AUTO_WORD_SEGMENTATION &&
                       HIWORD(wParam) == BN_CLICKED) {
                if (IsDlgButtonChecked(
                        hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION) ==
                    BST_CHECKED) {
                    SendDlgItemMessageW(
                        hwndDlg, IDC_COMBO_CORRECTION_LEVEL, CB_SETCURSEL,
                        CorrectionLevelToConfigIndex(
                            CorrectionLevel::Experimental),
                        0);
                    // English protection comes with it - see
                    // EnglishProtectionLevelForAutoWordSegmentation.
                    const LRESULT english = SendDlgItemMessageW(
                        hwndDlg, IDC_COMBO_ENGLISH_PROTECTION, CB_GETCURSEL,
                        0, 0);
                    if (english != CB_ERR) {
                        const EnglishProtectionLevel current =
                            NormalizeEnglishProtectionLevelValue(
                                static_cast<DWORD>(english));
                        const EnglishProtectionLevel wanted =
                            EnglishProtectionLevelForAutoWordSegmentation(
                                current);
                        if (wanted != current) {
                            SendDlgItemMessageW(
                                hwndDlg, IDC_COMBO_ENGLISH_PROTECTION,
                                CB_SETCURSEL,
                                EnglishProtectionLevelToConfigIndex(wanted),
                                0);
                        }
                    }
                    // The other way round from ShowFreeTypingNote: free typing
                    // was on first.
                    if (IsDlgButtonChecked(hwndDlg, IDC_CHECK_FREE_TYPING) ==
                        BST_CHECKED) {
                        const bool english = IsMainDialogEnglish(hwndDlg);
                        MessageBoxW(hwndDlg,
                                    FreeTypingSplitsJoinedRunsNote(english),
                                    english ? L"Split joined words - Neokey"
                                            : L"Tách từ dính - Neokey",
                                    MB_OK | MB_ICONINFORMATION);
                    }
                }
                return TRUE;
            } else if (controlId == IDC_CHECK_FREE_TYPING &&
                       HIWORD(wParam) == BN_CLICKED) {
                // The correction level comes and goes with it - see
                // ApplyFreeTypingChoice, which the tray menu uses.
                const LRESULT chosen = SendDlgItemMessageW(
                    hwndDlg, IDC_COMBO_CORRECTION_LEVEL, CB_GETCURSEL, 0, 0);
                const CorrectionLevel current = chosen == CB_ERR
                    ? CorrectionLevel::Normal
                    : NormalizeCorrectionLevelValue(static_cast<DWORD>(chosen));
                if (IsDlgButtonChecked(hwndDlg, IDC_CHECK_FREE_TYPING) ==
                    BST_CHECKED) {
                    const CorrectionLevel wanted =
                        CorrectionLevelForFreeTyping(current);
                    if (wanted != current) {
                        g_dialogLevelBeforeFreeTyping = current;
                        SendDlgItemMessageW(
                            hwndDlg, IDC_COMBO_CORRECTION_LEVEL, CB_SETCURSEL,
                            CorrectionLevelToConfigIndex(wanted), 0);
                    } else {
                        g_dialogLevelBeforeFreeTyping.reset();
                    }
                    ShowFreeTypingNote(
                        hwndDlg, wanted != current,
                        wanted == CorrectionLevel::Experimental &&
                            IsDlgButtonChecked(
                                hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION) ==
                                BST_CHECKED);
                } else {
                    if (g_dialogLevelBeforeFreeTyping &&
                        current == CorrectionLevelForFreeTyping(
                                       *g_dialogLevelBeforeFreeTyping)) {
                        SendDlgItemMessageW(
                            hwndDlg, IDC_COMBO_CORRECTION_LEVEL, CB_SETCURSEL,
                            CorrectionLevelToConfigIndex(
                                *g_dialogLevelBeforeFreeTyping),
                            0);
                    }
                    g_dialogLevelBeforeFreeTyping.reset();
                }
                return TRUE;
            } else if (controlId == IDC_CHECK_ENABLE_FUZZY_INPUT &&
                       HIWORD(wParam) == BN_CLICKED) {
                MainFuzzyInputState* state =
                    GetMainFuzzyInputState(hwndDlg);
                if (IsDlgButtonChecked(
                        hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT) ==
                        BST_CHECKED &&
                    (!state || NormalizeFuzzyInputFlags(
                                   state->pending_flags) == 0)) {
                    const bool configured =
                        ConfigurePendingFuzzyInput(hwndDlg);
                    if (!configured || !state ||
                        NormalizeFuzzyInputFlags(state->pending_flags) == 0) {
                        CheckDlgButton(
                            hwndDlg, IDC_CHECK_ENABLE_FUZZY_INPUT,
                            BST_UNCHECKED);
                    }
                }
                UpdateFuzzyInputStatus(hwndDlg);
                return TRUE;
            } else if (controlId == IDC_BUTTON_FUZZY_INPUT_CONFIG &&
                       HIWORD(wParam) == BN_CLICKED) {
                ConfigurePendingFuzzyInput(hwndDlg);
                UpdateFuzzyInputStatus(hwndDlg);
                return TRUE;
            } else if (controlId == IDC_COMBO_CORRECTION_LEVEL &&
                       HIWORD(wParam) == CBN_SELCHANGE) {
                // Chosen by hand: it stays when free typing is switched off.
                g_dialogLevelBeforeFreeTyping.reset();
                const LRESULT selected = SendDlgItemMessageW(
                    hwndDlg, IDC_COMBO_CORRECTION_LEVEL,
                    CB_GETCURSEL, 0, 0);
                if (selected == CB_ERR ||
                    NormalizeCorrectionLevelValue(
                        static_cast<DWORD>(selected)) !=
                        CorrectionLevel::Experimental) {
                    CheckDlgButton(
                        hwndDlg, IDC_CHECK_AUTO_WORD_SEGMENTATION,
                        BST_UNCHECKED);
                }
                return TRUE;
            } else if (const int page = ConfigPageForButton(controlId)) {
                ShowConfigPage(hwndDlg, page);
                return TRUE;
            } else if (controlId == IDC_RADIO_TELEX ||
                       controlId == IDC_RADIO_SIMPLE_TELEX ||
                       controlId == IDC_RADIO_VNI) {
                // The radio has already taken the click - these are
                // BS_AUTORADIOBUTTON, and BN_CLICKED arrives after the state
                // changed - so this only has to follow it.
                UpdateVniNumpadAvailability(hwndDlg);
                return TRUE;
            } else if (controlId == IDC_BUTTON_CORRECTION_HELP) {
                const bool isEng = IsMainDialogEnglish(hwndDlg);
                ShowCorrectionHelpDialog(hwndDlg, isEng ? 1 : 0);
                return TRUE;
            } else if (controlId == IDC_COMBO_LANGUAGE) {
                if (HIWORD(wParam) == CBN_SELCHANGE) {
                    const bool isEng = IsMainDialogEnglish(hwndDlg);
                    TranslateDialog(hwndDlg, isEng ? 1 : 0);
                    UpdateDialogIcon(hwndDlg);
                }
                return TRUE;
            } else if (controlId == IDC_CHECK_ENABLE_LOG) {
                if (HIWORD(wParam) == BN_CLICKED) {
                    if (IsDlgButtonChecked(hwndDlg, IDC_CHECK_ENABLE_LOG) == BST_CHECKED) {
                        const bool isEng = IsMainDialogEnglish(hwndDlg);
                        int result = 0;
                        if (isEng) {
                            result = MessageBoxW(
                                hwndDlg,
                                L"WARNING: Enabling debug logging may slightly affect typing performance and will record raw keystroke information for troubleshooting. Only enable this option if absolutely necessary for debugging.\n\nAre you sure you want to enable logging?",
                                L"Debug Warning",
                                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2
                            );
                        } else {
                            result = MessageBoxW(
                                hwndDlg,
                                L"CẢNH BÁO: Bật ghi nhật ký (log) có thể ảnh hưởng nhỏ đến hiệu năng gõ và ghi lại thông tin phím nhấn thô phục vụ gỡ lỗi. Chỉ bật tùy chọn này khi thực sự cần thiết để debug.\n\nBạn có chắc chắn muốn bật ghi log không?",
                                L"Cảnh báo gỡ lỗi",
                                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2
                            );
                        }
                        if (result != IDYES) {
                            CheckDlgButton(hwndDlg, IDC_CHECK_ENABLE_LOG, BST_UNCHECKED);
                        }
                    }
                }
                return TRUE;
            } else if (controlId == IDC_BUTTON_SHORTHAND_TABLE) {
                DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SHORTHAND_DIALOG), hwndDlg, ShorthandDialogProc, 0);
                return TRUE;
            } else if (controlId == IDC_BUTTON_APP_PROFILES) {
                const IMEConfig dialog_config = ReadConfigFromDialog(hwndDlg);
                const AppProfilesDialogInit init{
                    dialog_config.input_method,
                    dialog_config.typing_mode == 0};
                DialogBoxParamW(
                    GetModuleHandleW(nullptr),
                    MAKEINTRESOURCEW(IDD_APP_PROFILES_DIALOG), hwndDlg,
                    AppProfilesDialogProc,
                    reinterpret_cast<LPARAM>(&init));
                return TRUE;
            } else if (controlId == IDC_BUTTON_DIRECT_APPS) {
                DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_DIRECT_APPS_DIALOG), hwndDlg, DirectAppsDialogProc, 0);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE: {
            EndDialog(hwndDlg, IDCANCEL);
            g_isDialogActive = false;
            g_hwndDlg = nullptr;
            return TRUE;
        }
        case WM_NCDESTROY: {
            delete GetMainFuzzyInputState(hwndDlg);
            SetWindowLongPtrW(hwndDlg, GWLP_USERDATA, 0);
            if (g_mainDialogLayout.hwnd == hwndDlg) {
                g_mainDialogLayout = {};
            }
            if (g_hDlgIconBig) {
                DestroyIcon(g_hDlgIconBig);
                g_hDlgIconBig = nullptr;
            }
            if (g_hDlgIconSmall) {
                DestroyIcon(g_hDlgIconSmall);
                g_hDlgIconSmall = nullptr;
            }
            break;
        }
    }
    return FALSE;
}

// A text service asking for something to be remembered about its host.
//
// The service cannot write the settings itself: inside a packaged application
// its write is caught by the package and never reaches the registry, which is
// what left Windows Terminal typing Vietnamese after Neokey had been switched
// to English. See tray_ipc.hpp. So it says what it wants and this decides,
// reading the real settings, which it can because it is not in a package.
//
// The request arrives from another process and is treated as data: the name is
// normalised and checked before anything is done with it, and the kind must be
// one of the three. What the request cannot do is state a conclusion - it names
// an application and an event, never a setting to write.
LRESULT ApplyServiceConfigRequest(HWND hwnd,
                               const vn_ime::tray_ipc::ConfigRequest& request) {
    if (request.version != vn_ime::tray_ipc::kProtocolVersion) {
        return false;
    }
    const size_t name_length = wcsnlen(
        request.process_name, vn_ime::tray_ipc::kMaxProcessNameChars + 1);
    if (name_length > vn_ime::tray_ipc::kMaxProcessNameChars) return FALSE;
    const std::wstring process_name = NormalizeProcessName(
        std::wstring(request.process_name, name_length));
    if (!IsValidAppProfileProcessName(process_name)) {
        return false;
    }
    const size_t path_length = wcsnlen(
        request.process_path, vn_ime::tray_ipc::kMaxProcessPathChars);
    const std::wstring process_path(request.process_path, path_length);

    if (request.kind == static_cast<uint32_t>(
            vn_ime::tray_ipc::RequestKind::QueryInputMode)) {
        // Revisions can repeat. Local saves invalidate at once, and the age
        // bound prevents an unobserved external save staying stale forever.
        const auto revision = ReadConfigRevision();
        const IMEConfig& config = g_trayConfigCache.Read(
            revision, GetTickCount64(), LoadConfigFromRegistry);
        return static_cast<LRESULT>(vn_ime::tray_ipc::EncodeInputProfile(
            ResolveEffectiveAppInputProfile(config.enable_app_input_profiles,
                config.app_input_profiles, process_name,
                config.typing_mode == 0, config.input_method)));
    }
    IMEConfig config = LoadConfigFromRegistry();
    bool changed = false;
    bool record_path = false;
    switch (static_cast<vn_ime::tray_ipc::RequestKind>(request.kind)) {
        case vn_ime::tray_ipc::RequestKind::LearnAutomaticOff:
            if (IsAppInputProfileListFull(
                    config.app_input_profiles, process_name)) {
                return false;
            }
            changed = LearnAutomaticOffOnDeactivate(config, process_name);
            record_path = changed;
            break;
        case vn_ime::tray_ipc::RequestKind::RestoreAutomatic:
            changed = RestoreAutomaticAppInputProfileOnActivate(
                config, process_name);
            break;
        case vn_ime::tray_ipc::RequestKind::ToggleMode: {
            const AppInputUpdateResult result =
                ToggleUserInputMode(config, process_name);
            changed = result.changed;
            record_path = result.target != AppInputUpdateTarget::Global;
            break;
        }
        default:
            return false;
    }
    if (record_path && !process_path.empty()) {
        record_path = UpsertAppProfilePath(
            config.app_profile_paths, process_name, process_path);
    } else {
        record_path = false;
    }
    if (!changed && !record_path) {
        // Nothing to do is not a failure: the service asks on every activation
        // and most of those have nothing to record.
        return true;
    }
    const bool save_succeeded = SaveConfigToRegistry(config, true);
    g_trayConfigCache.Invalidate();
    if (!save_succeeded) {
        return false;
    }
    UpdateTrayIcon(hwnd);
    if (g_isDialogActive && g_hwndDlg) {
        UpdateDialogIcon(g_hwndDlg);
    }
    return true;
}

// uninstall.bat's job for a portable copy, with its -KeepUserData as a
// checkbox. The uninstall runs in a process of its own: it closes this tray.
void ConfirmPortableUninstall(HWND owner) {
    const bool vietnamese = setup::UserPrefersVietnamese();
    TASKDIALOG_BUTTON buttons[] = {
        {IDOK, vietnamese ? L"Gỡ cài đặt" : L"Uninstall"},
    };
    TASKDIALOGCONFIG dialog{};
    dialog.cbSize = sizeof(dialog);
    dialog.hwndParent = owner;
    dialog.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    dialog.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    dialog.pszWindowTitle = L"Neokey";
    dialog.pszMainIcon = TD_WARNING_ICON;
    dialog.pszMainInstruction = vietnamese ? L"Gỡ Neokey khỏi máy này?" : L"Remove Neokey from this computer?";
    dialog.pszContent = vietnamese
        ? L"Bộ gõ sẽ được gỡ đăng ký cho mọi tài khoản, cùng với cài đặt và tệp log của bạn. Windows sẽ hỏi quyền Quản trị viên một lần.\n\nCác ứng dụng đang mở vẫn giữ Neokey đến khi được đóng và mở lại."
        : L"The input method is unregistered for every account, along with your settings and log. Windows will ask for Administrator permission once.\n\nApps that are already open keep Neokey until they are closed and reopened.";
    dialog.cButtons = static_cast<UINT>(std::size(buttons));
    dialog.pButtons = buttons;
    dialog.nDefaultButton = IDCANCEL;
    dialog.pszVerificationText = vietnamese ? L"Giữ lại bảng gõ tắt tôi đã nhập" : L"Keep the shorthand table I typed";
    int pressed = 0;
    BOOL keep_shorthand = FALSE;
    if (FAILED(TaskDialogIndirect(&dialog, &pressed, nullptr, &keep_shorthand)) || pressed != IDOK) {
        return;
    }
    if (!setup::StartSelf(keep_shorthand ? L"--uninstall --keep-user-data" : L"--uninstall")) {
        MessageBoxW(owner,
                    vietnamese ? L"Không khởi động được bước gỡ cài đặt." : L"The uninstall could not be started.",
                    L"Neokey", MB_OK | MB_ICONERROR);
    }
}

LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    // Not a constant, so it cannot be a switch label. Without this the icon is
    // gone for the rest of the session the first time Explorer restarts, and
    // the whole menu goes with it - there is no other way back to it.
    if (uMsg == WM_COPYDATA) {
        const COPYDATASTRUCT* payload =
            reinterpret_cast<const COPYDATASTRUCT*>(lParam);
        if (!payload || payload->dwData != vn_ime::tray_ipc::kConfigRequestId ||
            payload->cbData != sizeof(vn_ime::tray_ipc::ConfigRequest) ||
            !payload->lpData) {
            return FALSE;
        }
        // Copied out of the sender's memory before anything reads it twice.
        vn_ime::tray_ipc::ConfigRequest request;
        memcpy(&request, payload->lpData, sizeof(request));
        return ApplyServiceConfigRequest(hwnd, request);
    }

    const UINT taskbar_created = TaskbarCreatedMessage();
    if (taskbar_created != 0 && uMsg == taskbar_created) {
        // A taskbar that came back may have come back a different size.
        RebuildTrayGlyphIcons();
        AddTrayIcon(hwnd);
        UpdateTrayIcon(hwnd);
        return 0;
    }
    switch (uMsg) {
        case WM_CREATE: {
            RebuildTrayGlyphIcons();

            // An elevated instance would otherwise never hear Explorer, which
            // runs at a lower integrity level, announce the restart.
            if (taskbar_created != 0) {
                ChangeWindowMessageFilterEx(
                    hwnd, taskbar_created, MSGFLT_ALLOW, nullptr);
            }

            AddTrayIcon(hwnd);
            UpdateTrayIcon(hwnd);

            // Start registry watching
            g_registryWatchShutdownEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            g_registryWatchEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (g_registryWatchShutdownEvent && g_registryWatchEvent) {
                g_registryWatchThread = CreateThread(
                    nullptr, 0, TrayRegistryWatchThreadProc, hwnd, 0, nullptr);
            }
            if (!g_registryWatchThread) {
                if (g_registryWatchShutdownEvent) {
                    CloseHandle(g_registryWatchShutdownEvent);
                    g_registryWatchShutdownEvent = nullptr;
                }
                if (g_registryWatchEvent) {
                    CloseHandle(g_registryWatchEvent);
                    g_registryWatchEvent = nullptr;
                }
            }

            // Told rather than asked - see ForegroundChangedProc. A failure
            // here is not fatal; the timer below still catches up.
            g_foregroundHook = SetWinEventHook(
                EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                ForegroundChangedProc, 0, 0,
                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

            // Set timer for active app polling (every 200ms)
            SetTimer(hwnd, kForegroundPollTimerId, 200, nullptr);

            // For WM_WTSSESSION_CHANGE: an unlock can bring the lock screen's
            // input method into the session, as a restart brings the sign-in
            // screen's.
            if (!WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION)) {
                vn_ime::logger::LogFormat(
                    vn_ime::logger::Level::Warning,
                    L"WTSRegisterSessionNotification failed: %lu", GetLastError());
            }

            RefreshActiveProcessFromForeground();
            UpdateGlobalHotkeyRegistration(hwnd);
            return 0;
        }
        case WM_USER_FOREGROUND_CHANGED: {
            if (RefreshActiveProcessFromForeground()) {
                UpdateTrayIcon(hwnd);
                if (g_isDialogActive && g_hwndDlg) {
                    UpdateDialogIcon(g_hwndDlg);
                }
            }
            return 0;
        }
        case WM_USER_SHOW_SETTINGS: {
            if (!g_isDialogActive) {
                g_isDialogActive = true;
                DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_CONFIG_DIALOG), hwnd, DialogProc, 0);
            } else {
                if (g_hwndDlg) {
                    SetForegroundWindow(g_hwndDlg);
                }
            }
            return 0;
        }
        case WM_USER_CONFIG_CHANGED: {
            g_trayConfigCache.Invalidate();
            UpdateTrayIcon(hwnd);
            if (g_isDialogActive && g_hwndDlg) {
                UpdateDialogIcon(g_hwndDlg);
            }
            UpdateGlobalHotkeyRegistration(hwnd);
            return 0;
        }
        case WM_USER_UPDATE_AVAILABLE: {
            std::unique_ptr<std::wstring> offered(
                reinterpret_cast<std::wstring*>(lParam));
            if (offered && vn_ime::IsSafeReleaseTag(*offered)) {
                g_offeredReleaseTag = *offered;
                const IMEConfig config = LoadConfigFromRegistry();
                ShowUpdateAvailableBalloon(hwnd, g_offeredReleaseTag,
                                           config.typing_mode == 0);
            }
            return 0;
        }
        case WM_WTSSESSION_CHANGE: {
            if (wParam == WTS_SESSION_UNLOCK) {
                vn_ime::logger::Log(vn_ime::logger::Level::Info,
                                    L"Session unlocked; checking the input method");
                g_unlockChecksLeft = 2;
                SetTimer(hwnd, kUnlockInputTimerId, kUnlockFirstCheckMs, nullptr);
            }
            return 0;
        }
        case WM_HOTKEY: {
            if (wParam == static_cast<WPARAM>(kGlobalHotkeyId)) {
                // The foreground poll runs every 200ms, so it can still be one
                // tick behind an Alt+Tab followed straight away by Alt+Z.
                RefreshActiveProcessFromForeground();
                ToggleTrayInputMode();
                UpdateTrayIcon(hwnd);
                if (g_isDialogActive && g_hwndDlg) {
                    UpdateDialogIcon(g_hwndDlg);
                }
            }
            return 0;
        }
        case WM_TIMER: {
            if (wParam == kForegroundPollTimerId) {
                g_trayClickState.Advance(TrayClickEvent::ForegroundTimer);

                // On a slow tick rather than at startup alone: the other
                // service usually appears after the machine wakes, which is
                // exactly the case that gets reported, and a startup-only check
                // would be looking at the wrong moment. Warning again after it
                // goes away and comes back is deliberate for the same reason.
                // An update replaces this program's file while this copy keeps
                // running from memory. From then on the tray writes settings
                // the way its build understood them and the freshly installed
                // service reads them the way its build expects, so a setting
                // changed from the tray quietly does nothing. Noticed on the
                // same tick as everything else, and acted on by handing over to
                // the build that was installed.
                const ULONGLONG ime_scan_now = GetTickCount64();
                if (g_lastCompetingImeScanTick == 0 ||
                    ime_scan_now - g_lastCompetingImeScanTick >=
                        kCompetingImeScanIntervalMs) {
                    g_lastCompetingImeScanTick = ime_scan_now;

                    static const BinaryStamp started_with =
                        ReadBinaryStamp(OwnExecutablePath());
                    if (ShouldRestartForUpdatedBuild(
                            started_with, ReadBinaryStamp(OwnExecutablePath()),
                            g_isDialogActive)) {
                        RestartIntoUpdatedBuild(hwnd);
                        return 0;
                    }

                    const std::wstring competing =
                        FindRunningCompetingVietnameseIme();
                    if (competing != g_runningCompetingIme) {
                        vn_ime::logger::LogFormat(
                            vn_ime::logger::Level::Info,
                            competing.empty()
                                ? L"Competing input method no longer running: %ls"
                                : L"Competing input method running: %ls",
                            competing.empty() ? g_runningCompetingIme.c_str()
                                              : competing.c_str());
                        g_runningCompetingIme = competing;
                        UpdateTrayIcon(hwnd);
                    }
                    if (competing.empty()) {
                        g_warnedCompetingIme.clear();
                    } else if (competing != g_warnedCompetingIme) {
                        g_warnedCompetingIme = competing;
                        const IMEConfig ime_config = LoadConfigFromRegistry();
                        ShowCompetingImeBalloon(hwnd, competing,
                                                ime_config.typing_mode == 0);
                    }
                }
                // The release check has its own, much slower gate. The two-day
                // interval lives in the registry so that it survives a restart
                // - this only decides how often that value is worth reading.
                static ULONGLONG last_update_poll_tick = 0;
                const ULONGLONG update_poll_now = GetTickCount64();
                if (last_update_poll_tick == 0 ||
                    update_poll_now - last_update_poll_tick >=
                        kUpdateCheckPollIntervalMs) {
                    last_update_poll_tick = update_poll_now;
                    MaybeStartUpdateCheck(hwnd, LoadConfigFromRegistry());
                }
                // Still here as a backstop for a hook that failed to install or
                // a change that slipped past it - see ForegroundChangedProc.
                if (GetForegroundWindow() != g_lastForegroundHwnd &&
                    RefreshActiveProcessFromForeground()) {
                    UpdateTrayIcon(hwnd);
                    if (g_isDialogActive && g_hwndDlg) {
                        UpdateDialogIcon(g_hwndDlg);
                    }
                }
                // Alt+Z may be held by an app that is running now and gone
                // later, so keep asking for it - but only every few seconds,
                // and only while it is not ours.
                const ULONGLONG now = GetTickCount64();
                if (!g_globalHotkeyState.registered() &&
                    now - g_lastGlobalHotkeyRetryTick >=
                        GlobalHotkeyState::kRetryIntervalMs) {
                    g_lastGlobalHotkeyRetryTick = now;
                    UpdateGlobalHotkeyRegistration(hwnd);
                }
            } else if (wParam == kUnlockInputTimerId) {
                RestoreDefaultInputAfter(L"Unlock");
                if (--g_unlockChecksLeft > 0) {
                    SetTimer(hwnd, kUnlockInputTimerId, kUnlockSecondCheckMs, nullptr);
                } else {
                    KillTimer(hwnd, kUnlockInputTimerId);
                    // A warning given while the screen was locked was never
                    // seen, and another input method often starts again on
                    // waking. Look now, and warn again if one is running.
                    g_warnedCompetingIme.clear();
                    g_lastCompetingImeScanTick = 0;
                }
            } else if (wParam == kTraySingleClickTimerId) {
                KillTimer(hwnd, kTraySingleClickTimerId);
                const TrayClickAction action = g_trayClickState.Advance(
                    TrayClickEvent::SingleClickTimer);
                // A click that decides to do nothing looks exactly like a click
                // that did something and could not save it.
                vn_ime::logger::LogFormat(
                    vn_ime::logger::Level::Info,
                    L"Tray single click: action=%d app=%ls",
                    static_cast<int>(action),
                    g_lastActiveProcessName.empty()
                        ? L"<none>"
                        : g_lastActiveProcessName.c_str());
                if (action == TrayClickAction::ToggleInputMode) {
                    ToggleTrayInputMode();
                    UpdateTrayIcon(hwnd);
                    if (g_isDialogActive && g_hwndDlg) {
                        UpdateDialogIcon(g_hwndDlg);
                    }
                }
            }
            return 0;
        }
        case WM_TRAYICON_MSG: {
            if (lParam == WM_LBUTTONDOWN) {
                if (g_trayClickState.Advance(
                        TrayClickEvent::LeftButtonDown) ==
                    TrayClickAction::ArmSingleClickTimer) {
                    if (SetTimer(
                            hwnd, kTraySingleClickTimerId,
                            GetDoubleClickTime(), nullptr) == 0) {
                        if (g_trayClickState.Advance(
                                TrayClickEvent::SingleClickTimerArmFailed) ==
                            TrayClickAction::ToggleInputMode) {
                            ToggleTrayInputMode();
                            UpdateTrayIcon(hwnd);
                            if (g_isDialogActive && g_hwndDlg) {
                                UpdateDialogIcon(g_hwndDlg);
                            }
                        }
                    }
                }
            } else if (lParam == NIN_BALLOONUSERCLICK) {
                // The balloon says a release exists; this is where the user is
                // actually asked, because a balloon has no buttons of its own.
                if (!g_offeredReleaseTag.empty()) {
                    const IMEConfig config = LoadConfigFromRegistry();
                    const std::wstring version = g_offeredReleaseTag;
                    OfferReleaseToUser(hwnd, version, config.typing_mode == 0);
                }
            } else if (lParam == WM_LBUTTONDBLCLK) {
                if (g_trayClickState.Advance(
                        TrayClickEvent::LeftButtonDoubleClick) ==
                    TrayClickAction::CancelSingleClickTimerAndOpenConfig) {
                    KillTimer(hwnd, kTraySingleClickTimerId);
                    PostMessageW(hwnd, WM_USER_SHOW_SETTINGS, 0, 0);
                }
            } else if (lParam == WM_RBUTTONUP) {
                POINT pt;
                GetCursorPos(&pt);
                HMENU hMenu = CreatePopupMenu();
                if (hMenu) {
                    IMEConfig config = LoadConfigFromRegistry();
                    const ResolvedAppInputProfile effective =
                        ResolveTrayAppInputProfile(config);
                    
                    // Input method checks
                    UINT telexCheck = (effective.enabled && effective.input_method == core::InputMethod::Telex) ? MF_CHECKED : MF_UNCHECKED;
                    UINT stelexCheck = (effective.enabled && effective.input_method == core::InputMethod::SimpleTelex) ? MF_CHECKED : MF_UNCHECKED;
                    UINT vniCheck = (effective.enabled && effective.input_method == core::InputMethod::VNI) ? MF_CHECKED : MF_UNCHECKED;
                    UINT offCheck = !effective.enabled ? MF_CHECKED : MF_UNCHECKED;

                    // Options checks
                    UINT shorthandCheck = config.enable_shorthand ? MF_CHECKED : MF_UNCHECKED;
                    UINT autocorrectCheck = config.enable_auto_correct ? MF_CHECKED : MF_UNCHECKED;
                    UINT freeTypingCheck = config.enable_free_typing ? MF_CHECKED : MF_UNCHECKED;
                    UINT underscoreCheck = config.underscore_as_separator ? MF_CHECKED : MF_UNCHECKED;

                    // Which language the menu is written in, not which mode
                    // the app is in. These were the same test once, and an app
                    // switched off turned the whole menu English: effective is
                    // false both when this app is off and when the user is
                    // typing English, and only the second of those is about
                    // language. typing_mode is what the rest of the program
                    // reads for this.
                    const bool vietnamese_menu = config.typing_mode == 0;
                    // A portable copy has no entry in Windows Settings to be
                    // removed from; this is where uninstall.bat's job went.
                    // Offered for an older portable copy in another folder
                    // too: the uninstall does not depend on which folder
                    // Windows loads Neokey from.
                    const setup::InstallState install_state =
                        setup::ReadInstallState(setup::ExecutableDirectory());
                    const bool offer_uninstall =
                        install_state.registered && !install_state.installed_by_setup;

                    // Which application this menu is about, written at the top
                    // of it. The choice lands on the last window that had
                    // focus, which is not always the one being looked at -
                    // opening this menu does not change it, so a click meant
                    // for Notepad went to whatever was focused before it.
                    // Nothing here said so, and the setting appeared to do
                    // nothing at all.
                    std::wstring scope_label = vietnamese_menu
                        ? L"Đang chỉnh: " : L"Applies to: ";
                    scope_label += g_lastActiveProcessName.empty()
                        ? (vietnamese_menu ? L"thiết lập chung"
                                           : L"the global setting")
                        : g_lastActiveProcessName;
                    AppendMenuW(
                        hMenu, MF_STRING | MF_DISABLED | MF_GRAYED, 0,
                        scope_label.c_str());
                    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

                    if (vietnamese_menu) { // VIE
                        AppendMenuW(hMenu, MF_STRING | telexCheck, ID_TRAY_METHOD_TELEX, L"Kiểu gõ: Telex");
                        AppendMenuW(hMenu, MF_STRING | stelexCheck, ID_TRAY_METHOD_STELEX, L"Kiểu gõ: Telex đơn giản");
                        AppendMenuW(hMenu, MF_STRING | vniCheck, ID_TRAY_METHOD_VNI, L"Kiểu gõ: VNI");
                        AppendMenuW(hMenu, MF_STRING | offCheck, ID_TRAY_METHOD_OFF, L"Tắt cho ứng dụng");
                        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                        AppendMenuW(hMenu, MF_STRING | autocorrectCheck, ID_TRAY_TOGGLE_AUTOCORRECT, L"Tự động sửa lỗi");
                        AppendMenuW(hMenu, MF_STRING | shorthandCheck, ID_TRAY_TOGGLE_SHORTHAND, L"Cho phép gõ tắt");
                        AppendMenuW(hMenu, MF_STRING | freeTypingCheck, ID_TRAY_TOGGLE_FREE_TYPING, L"Gõ tự do (tên ghép, đặt tên tệp)");
                        AppendMenuW(hMenu, MF_STRING | underscoreCheck, ID_TRAY_TOGGLE_UNDERSCORE, L"Dấu _ ngắt từ như khoảng trắng");
                        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                        AppendMenuW(hMenu, MF_STRING, ID_TRAY_SETTINGS, L"Cài đặt...");
                        AppendMenuW(hMenu, MF_STRING, ID_TRAY_SHORTHAND, L"Bảng gõ tắt...");
                        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                        if (offer_uninstall) {
                            AppendMenuW(hMenu, MF_STRING, ID_TRAY_UNINSTALL, L"Gỡ cài đặt Neokey...");
                        }
                        AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"Thoát");
                    } else { // ENG
                        AppendMenuW(hMenu, MF_STRING | telexCheck, ID_TRAY_METHOD_TELEX, L"Typing method: Telex");
                        AppendMenuW(hMenu, MF_STRING | stelexCheck, ID_TRAY_METHOD_STELEX, L"Typing method: Simple Telex");
                        AppendMenuW(hMenu, MF_STRING | vniCheck, ID_TRAY_METHOD_VNI, L"Typing method: VNI");
                        AppendMenuW(hMenu, MF_STRING | offCheck, ID_TRAY_METHOD_OFF, L"Off for this app");
                        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                        AppendMenuW(hMenu, MF_STRING | autocorrectCheck, ID_TRAY_TOGGLE_AUTOCORRECT, L"Auto-correct");
                        AppendMenuW(hMenu, MF_STRING | shorthandCheck, ID_TRAY_TOGGLE_SHORTHAND, L"Enable shorthand");
                        AppendMenuW(hMenu, MF_STRING | freeTypingCheck, ID_TRAY_TOGGLE_FREE_TYPING, L"Free typing (joined names, file names)");
                        AppendMenuW(hMenu, MF_STRING | underscoreCheck, ID_TRAY_TOGGLE_UNDERSCORE, L"Underscore separates words");
                        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                        AppendMenuW(hMenu, MF_STRING, ID_TRAY_SETTINGS, L"Settings...");
                        AppendMenuW(hMenu, MF_STRING, ID_TRAY_SHORTHAND, L"Shorthand table...");
                        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
                        if (offer_uninstall) {
                            AppendMenuW(hMenu, MF_STRING, ID_TRAY_UNINSTALL, L"Uninstall Neokey...");
                        }
                        AppendMenuW(hMenu, MF_STRING, ID_TRAY_EXIT, L"Exit");
                    }

                    SetForegroundWindow(hwnd);
                    TrackPopupMenu(hMenu, TPM_LEFTALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
                    DestroyMenu(hMenu);
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            WORD commandId = LOWORD(wParam);
            if (commandId == ID_TRAY_EXIT) {
                DestroyWindow(hwnd);
            } else if (commandId == ID_TRAY_SETTINGS) {
                PostMessageW(hwnd, WM_USER_SHOW_SETTINGS, 0, 0);
            } else if (commandId == ID_TRAY_SHORTHAND) {
                DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SHORTHAND_DIALOG), hwnd, ShorthandDialogProc, 0);
            } else if (commandId == ID_TRAY_METHOD_TELEX) {
                ApplyTrayInputMode(AppInputMode::Telex);
                UpdateTrayIcon(hwnd);
            } else if (commandId == ID_TRAY_METHOD_STELEX) {
                ApplyTrayInputMode(AppInputMode::SimpleTelex);
                UpdateTrayIcon(hwnd);
            } else if (commandId == ID_TRAY_METHOD_VNI) {
                ApplyTrayInputMode(AppInputMode::VNI);
                UpdateTrayIcon(hwnd);
            } else if (commandId == ID_TRAY_METHOD_OFF) {
                ApplyTrayInputMode(AppInputMode::Off);
                UpdateTrayIcon(hwnd);
            } else if (commandId == ID_TRAY_TOGGLE_SHORTHAND) {
                IMEConfig config = LoadConfigFromRegistry();
                config.enable_shorthand = !config.enable_shorthand;
                SaveConfigWithFeedback(hwnd, config);
            } else if (commandId == ID_TRAY_TOGGLE_AUTOCORRECT) {
                IMEConfig config = LoadConfigFromRegistry();
                NoteCorrectionLevelChosen(
                    config, config.enable_auto_correct ? CorrectionLevel::Off
                                                       : CorrectionLevel::Normal);
                SaveConfigWithFeedback(hwnd, config);
            } else if (commandId == ID_TRAY_TOGGLE_FREE_TYPING) {
                IMEConfig config = LoadConfigFromRegistry();
                const CorrectionLevel level_before = config.auto_correct_level;
                // The same bundle the settings window applies.
                ApplyFreeTypingChoice(config, !config.enable_free_typing);
                const bool saved = SaveConfigWithFeedback(hwnd, config);
                vn_ime::logger::LogFormat(
                    vn_ime::logger::Level::Info,
                    L"Tray free typing: on=%s, correction level %d -> %d, "
                    L"kept to restore=%d, saved=%s",
                    config.enable_free_typing ? L"true" : L"false",
                    static_cast<int>(level_before),
                    static_cast<int>(config.auto_correct_level),
                    config.correction_level_before_free_typing
                        ? static_cast<int>(
                              *config.correction_level_before_free_typing)
                        : -1,
                    saved ? L"true" : L"false");
                if (saved && config.enable_free_typing &&
                    NormalizeAutoWordSegmentationEnabled(
                        config.enable_auto_word_segmentation,
                        config.auto_correct_level)) {
                    // Already at Experimental, so the level did not move and
                    // the splitter is what there is to say.
                    ShowFreeTypingSplitterBalloon(hwnd,
                                                  config.typing_mode == 0);
                } else if (saved && config.auto_correct_level != level_before) {
                    ShowFreeTypingLevelBalloon(
                        hwnd, config.enable_free_typing,
                        config.auto_correct_level, config.typing_mode == 0);
                }
            } else if (commandId == ID_TRAY_TOGGLE_UNDERSCORE) {
                IMEConfig config = LoadConfigFromRegistry();
                config.underscore_as_separator = !config.underscore_as_separator;
                SaveConfigWithFeedback(hwnd, config);
            } else if (commandId == ID_TRAY_UNINSTALL) {
                ConfirmPortableUninstall(hwnd);
            }
            return 0;
        }
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
        case WM_DISPLAYCHANGE: {
            if (RebuildTrayGlyphIcons()) {
                UpdateTrayIcon(hwnd);
            }
            return 0;
        }
        case WM_DESTROY: {
            if (g_foregroundHook) {
                UnhookWinEvent(g_foregroundHook);
                g_foregroundHook = nullptr;
            }
            KillTimer(hwnd, kForegroundPollTimerId);
            KillTimer(hwnd, kTraySingleClickTimerId);
            KillTimer(hwnd, kUnlockInputTimerId);
            WTSUnRegisterSessionNotification(hwnd);
            g_trayClickState.Reset();
            UnregisterHotKey(hwnd, kGlobalHotkeyId);

            // Remove tray icon
            NOTIFYICONDATAW nid = { 0 };
            nid.cbSize = sizeof(NOTIFYICONDATAW);
            nid.hWnd = hwnd;
            nid.uID = IDI_TRAY_ICON;
            Shell_NotifyIconW(NIM_DELETE, &nid);

            // Shutdown registry watch
            if (g_registryWatchShutdownEvent) {
                SetEvent(g_registryWatchShutdownEvent);
            }
            if (g_registryWatchThread) {
                WaitForSingleObject(g_registryWatchThread, INFINITE);
                CloseHandle(g_registryWatchThread);
                g_registryWatchThread = nullptr;
            }
            if (g_registryWatchShutdownEvent) {
                CloseHandle(g_registryWatchShutdownEvent);
                g_registryWatchShutdownEvent = nullptr;
            }
            if (g_registryWatchEvent) {
                CloseHandle(g_registryWatchEvent);
                g_registryWatchEvent = nullptr;
            }

            if (g_hIconV) DestroyIcon(g_hIconV);
            if (g_hIconE) DestroyIcon(g_hIconE);
            if (g_hDlgIconBig) {
                DestroyIcon(g_hDlgIconBig);
                g_hDlgIconBig = nullptr;
            }
            if (g_hDlgIconSmall) {
                DestroyIcon(g_hDlgIconSmall);
                g_hDlgIconSmall = nullptr;
            }
            DestroyModernUiResources();

            PostQuitMessage(0);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, uMsg, wParam, lParam);
    }
}

int WINAPI WinMain(HINSTANCE hInstance, [[maybe_unused]] HINSTANCE hPrevInstance, [[maybe_unused]] LPSTR lpCmdLine, [[maybe_unused]] int nCmdShow) {
    GdiplusScope gdiplus_scope;
    // Initialize common controls for modern styling (DPI and themes)
    INITCOMMONCONTROLSEX icex;
    icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
    icex.dwICC = ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&icex);

    // A setup command (--status, --verify, ...) is handled before anything
    // the tray does: it must neither be stopped by a running tray nor start
    // one of its own.
    {
        std::vector<std::wstring> arguments;
        int argument_count = 0;
        LPWSTR* argument_list = CommandLineToArgvW(GetCommandLineW(), &argument_count);
        if (argument_list != nullptr) {
            for (int index = 1; index < argument_count; ++index) {
                arguments.emplace_back(argument_list[index]);
            }
            LocalFree(argument_list);
        }
        const setup::SetupOptions setup_options = setup::ParseSetupArguments(arguments);
        if (!setup_options.error.empty() || setup_options.action != setup::SetupAction::None) {
            return setup::RunSetupCommand(setup_options);
        }
    }

    // Opened by hand from a release folder Windows does not load Neokey from:
    // the step install.bat used to be. Not for the installer's copy, which
    // its own setup registers, and not at a -silent start.
    if (std::wstring(GetCommandLineW()).find(L"-silent") == std::wstring::npos) {
        const std::wstring package_directory = setup::ExecutableDirectory();
        const setup::InstallState install_state = setup::ReadInstallState(package_directory);
        if (install_state.is_package && !install_state.registered_here && !install_state.installed_by_setup) {
            const bool vietnamese = setup::UserPrefersVietnamese();
            const std::wstring text = vietnamese
                ? L"Neokey chưa được cài từ thư mục này:\n" + package_directory +
                      L"\n\nCài đặt ngay? Windows sẽ hỏi quyền Quản trị viên một lần.\n\nSau khi cài, hãy giữ thư mục này ở nguyên vị trí."
                : L"Neokey is not installed from this folder:\n" + package_directory +
                      L"\n\nInstall it now? Windows will ask for Administrator permission once.\n\nAfter installing, keep this folder where it is.";
            if (MessageBoxW(nullptr, text.c_str(), L"Neokey", MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) == IDYES) {
                setup::SetupOptions install_options;
                install_options.action = setup::SetupAction::Install;
                return setup::RunSetupCommand(install_options);
            }
        }
    }

    // Single instance check using named Mutex
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\NeokeyConfigMutex");
    if (hMutex == nullptr) {
        return 0;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(hMutex);
        // A background start with the tray already there has nothing to do:
        // setup starts one after every install, and it must not open the
        // settings over a tray that setup could not close.
        const std::wstring existing_cmd_line = GetCommandLineW();
        if (existing_cmd_line.find(L"-silent") != std::wstring::npos) {
            return 0;
        }
        // Find existing hidden window and signal it to show settings
        HWND hwndExisting = FindWindowW(L"NeokeyTrayWindowClass", nullptr);
        if (hwndExisting) {
            PostMessageW(hwndExisting, WM_USER_SHOW_SETTINGS, 0, 0);
        }
        return 0;
    }

    // The tray has been a black box: it writes every setting the service reads
    // and said nothing about any of it, so a toggle that did not take could
    // only be investigated from the outside, by watching the registry. It reads
    // EnableLog itself, so this is the whole of the wiring.
    vn_ime::logger::Initialize();
    vn_ime::logger::Log(vn_ime::logger::Level::Info, L"Neokey tray started");

    // RICHEDIT50W powers syntax highlighting in the shorthand editor.
    HMODULE richEditModule = LoadLibraryW(L"Msftedit.dll");

    NotifyShellExecutableIconChanged();

    // Register hidden window class for tray icon and registry notifications
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = TrayWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = vn_ime::tray_ipc::kWindowClass;
    RegisterClassW(&wc);

    HWND hwndTray = CreateWindowExW(0, vn_ime::tray_ipc::kWindowClass,
                                 vn_ime::tray_ipc::kWindowTitle, 0, 0, 0,
                                 0, 0, nullptr, nullptr, hInstance,
                                 nullptr);
    if (!hwndTray) {
        if (richEditModule) {
            FreeLibrary(richEditModule);
        }
        CloseHandle(hMutex);
        return 0;
    }

    g_hwndTray = hwndTray;

    // Parse command line arguments: if user runs with "-silent", start in background
    std::wstring cmdLine = GetCommandLineW();
    if (cmdLine.find(L"-silent") == std::wstring::npos) {
        PostMessageW(hwndTray, WM_USER_SHOW_SETTINGS, 0, 0);
    } else {
        // Started with Windows: after a restart the session was on ENG US
        // though Neokey is the default. See RestoreDefaultInputAfter.
        RestoreDefaultInputAfter(L"Sign-in");
    }

    // Message loop
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(hwndTray);
    if (richEditModule) {
        FreeLibrary(richEditModule);
    }
    CloseHandle(hMutex);
    return 0;
}
