#include "MainWindow.h"

#include "FpsMonitor.h"
#include "../resources/resource.h"

#include <dwmapi.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace {

constexpr wchar_t kWindowClassName[] = L"SystemOfPerformanceGlassWindowClass";
constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT_PTR kStatsTimerId = 2;
constexpr UINT_PTR kFpsTimerId = 3;
constexpr UINT_PTR kFpsIntervalMs = 400;
constexpr UINT kAnimIntervalMs = 15;
constexpr UINT kStatsIntervalMs = 2000;

constexpr UINT WM_APP_PROGRESS = WM_APP + 1;
constexpr UINT WM_APP_DONE = WM_APP + 2;
constexpr UINT WM_APP_TRAY = WM_APP + 3;

constexpr UINT ID_TRAY_OPEN = 4001;
constexpr UINT ID_TRAY_FREERAM = 4002;
constexpr UINT ID_TRAY_OPTALL = 4003;
constexpr UINT ID_TRAY_EXIT = 4004;

// Mensaje registrado: la segunda instancia lo envía para mostrar la ventana de la primera.
constexpr wchar_t kShowWindowMessageName[] = L"SystemOfPerformance_ShowWindow";

constexpr float kLogicalWidth = 584.0f;
constexpr float kLogicalHeight = 764.0f;

constexpr std::array<int, 12> kIntervalSteps = {1, 2, 3, 5, 10, 15, 20, 30, 45, 60, 90, 120};

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif

#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif

#ifndef DWMWA_COLOR_NONE
#define DWMWA_COLOR_NONE 0xFFFFFFFE
#endif

enum DwmCornerPreferenceCompat {
    DwmCornerRound = 2
};

enum DwmSystemBackdropCompat {
    DwmBackdropNone = 1,
    DwmBackdropTransientWindow = 3
};

struct AccentPolicy {
    int AccentState;
    int AccentFlags;
    int GradientColor;
    int AnimationId;
};

struct WindowCompositionAttribData {
    int Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

bool IsWindowsTransparencyEnabled() {
    BOOL compositionEnabled = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&compositionEnabled)) || !compositionEnabled) {
        return false;
    }

    DWORD value = 1;
    DWORD size = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"EnableTransparency",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &size);

    if (status == ERROR_SUCCESS) {
        return value != 0;
    }
    return true;
}

bool EnableWindows10AcrylicFallback(HWND hwnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return false;
    using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttribData*);
    auto fn = reinterpret_cast<SetWindowCompositionAttributeFn>(
        GetProcAddress(user32, "SetWindowCompositionAttribute"));
    if (!fn) return false;

    AccentPolicy policy{};
    policy.AccentState = 4;
    policy.AccentFlags = 2;
    policy.GradientColor = static_cast<int>(0x66121824);

    WindowCompositionAttribData data{};
    data.Attrib = 19;
    data.pvData = &policy;
    data.cbData = sizeof(policy);
    return fn(hwnd, &data) != FALSE;
}

bool PointInRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

D2D1_COLOR_F LerpColor(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return D2D1::ColorF(
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t);
}

bool StepValue(float& current, float target, float speed = 0.24f) {
    const float diff = target - current;
    if (std::fabs(diff) < 0.004f) {
        if (current != target) {
            current = target;
            return true;
        }
        return false;
    }
    current += diff * speed;
    return true;
}

D2D1_COLOR_F WithAlpha(D2D1_COLOR_F c, float alphaMultiplier) {
    c.a *= alphaMultiplier;
    return c;
}

std::wstring FormatGB(uint64_t bytes) {
    const double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    std::wostringstream oss;
    oss << std::fixed << std::setprecision(1) << gb;
    return oss.str();
}

} // namespace

MainWindow::MainWindow(bool dryRun)
    : m_dryRun(dryRun)
    , m_cards{{
        {
            OptimizeTask::FreeRam,
            L"Liberar RAM",
            L"Limpia RAM y caché Standby",
            L"1",
            D2D1::ColorF(0.18f, 0.83f, 0.75f, 1.0f)
        },
        {
            OptimizeTask::CleanTempFiles,
            L"Limpiar Temporales",
            L"Elimina archivos Temp y Prefetch",
            L"2",
            D2D1::ColorF(0.22f, 0.74f, 0.97f, 1.0f)
        },
        {
            OptimizeTask::CleanAutoStart,
            L"Limpiar AutoStart",
            L"Elimina apps de inicio Windows",
            L"3",
            D2D1::ColorF(0.96f, 0.62f, 0.14f, 1.0f)
        },
        {
            OptimizeTask::CleanEventLogs,
            L"Limpiar Registros",
            L"Limpia visor de eventos Windows",
            L"4",
            D2D1::ColorF(0.66f, 0.55f, 0.98f, 1.0f)
        }
    }} {
    m_sessionInfo = GetSystemSessionInfo();
    m_memStats = GetMemoryStats();
    m_settings = LoadAutoSettings();
    m_lastIntervalCleanTick = GetTickCount64();
    m_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    if (m_settings.showFpsOverlay) {
        fps::Start();
    }

    m_availableDrives = GetFixedDriveLetters();
    {
        wchar_t winDir[MAX_PATH]{};
        if (GetWindowsDirectoryW(winDir, static_cast<UINT>(std::size(winDir))) != 0) {
            for (size_t i = 0; i < m_availableDrives.size(); ++i) {
                if (towupper(m_availableDrives[i]) == towupper(winDir[0])) {
                    m_selectedDriveIndex = static_cast<int>(i);
                    break;
                }
            }
        }
    }

    // Migra el valor Run antiguo a la tarea programada (admin) y refresca la ruta del exe.
    if (m_settings.startWithWindows && !m_dryRun) {
        SetStartWithWindows(true);
    }
}

MainWindow::~MainWindow() {
    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }
    RemoveTrayIcon();
    if (m_trayIcon) {
        DestroyIcon(m_trayIcon);
        m_trayIcon = nullptr;
    }
    DiscardDeviceResources();
    if (m_iconLarge) {
        DestroyIcon(m_iconLarge);
        m_iconLarge = nullptr;
    }
    if (m_iconSmall) {
        DestroyIcon(m_iconSmall);
        m_iconSmall = nullptr;
    }
}

bool MainWindow::CreateDeviceIndependentResources() {
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, m_d2dFactory.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(m_dwriteFactory.GetAddressOf()));
    if (FAILED(hr)) return false;

    const wchar_t* fontName = L"Segoe UI";

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"es-ES", m_titleFormat.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 12.2f, L"es-ES", m_subtitleFormat.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 15.2f, L"es-ES", m_cardTitleFormat.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 11.8f, L"es-ES", m_cardSubFormat.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 11.0f, L"es-ES", m_badgeFormat.GetAddressOf());
    if (FAILED(hr)) return false;
    m_badgeFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_badgeFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"es-ES", m_buttonFormat.GetAddressOf());
    if (FAILED(hr)) return false;
    m_buttonFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_buttonFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"es-ES", m_statusFormat.GetAddressOf());
    if (FAILED(hr)) return false;
    m_statusFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    hr = m_dwriteFactory->CreateTextFormat(
        fontName, nullptr, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, 11.2f, L"es-ES", m_creditsFormat.GetAddressOf());
    if (FAILED(hr)) return false;
    m_creditsFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    m_creditsFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    return true;
}

bool MainWindow::CreateDeviceResources() {
    if (m_renderTarget) return true;

    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    const UINT widthPx = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT heightPx = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(m_dpi),
        static_cast<float>(m_dpi));

    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        m_hwnd,
        D2D1::SizeU(widthPx, heightPx),
        D2D1_PRESENT_OPTIONS_NONE);

    HRESULT hr = m_d2dFactory->CreateHwndRenderTarget(rtProps, hwndProps, m_renderTarget.GetAddressOf());
    if (FAILED(hr)) return false;

    m_renderTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    hr = m_renderTarget->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), m_brush.GetAddressOf());
    if (FAILED(hr)) return false;

    D2D1_GRADIENT_STOP stops[3]{};
    stops[0].position = 0.0f;
    stops[0].color = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f);
    stops[1].position = 0.35f;
    stops[1].color = D2D1::ColorF(0.82f, 0.90f, 1.0f, 0.06f);
    stops[2].position = 1.0f;
    stops[2].color = D2D1::ColorF(0.20f, 0.30f, 0.45f, 0.02f);

    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> stopCollection;
    hr = m_renderTarget->CreateGradientStopCollection(stops, 3, stopCollection.GetAddressOf());
    if (SUCCEEDED(hr)) {
        m_renderTarget->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(
                D2D1::Point2F(0.0f, 0.0f),
                D2D1::Point2F(kLogicalWidth, kLogicalHeight)),
            stopCollection.Get(),
            m_glassSheenBrush.GetAddressOf());
    }

    if (m_iconLarge) {
        Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory;
        if (SUCCEEDED(CoCreateInstance(
                CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(wicFactory.GetAddressOf())))) {
            Microsoft::WRL::ComPtr<IWICBitmap> wicBitmap;
            if (SUCCEEDED(wicFactory->CreateBitmapFromHICON(m_iconLarge, wicBitmap.GetAddressOf()))) {
                Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
                if (SUCCEEDED(wicFactory->CreateFormatConverter(converter.GetAddressOf())) &&
                    SUCCEEDED(converter->Initialize(
                        wicBitmap.Get(),
                        GUID_WICPixelFormat32bppPBGRA,
                        WICBitmapDitherTypeNone,
                        nullptr,
                        0.0f,
                        WICBitmapPaletteTypeMedianCut))) {
                    m_renderTarget->CreateBitmapFromWicBitmap(
                        converter.Get(), nullptr, m_appIconBitmap.GetAddressOf());
                }
            }
        }
    }

    return true;
}

void MainWindow::DiscardDeviceResources() {
    m_appIconBitmap.Reset();
    m_glassSheenBrush.Reset();
    m_brush.Reset();
    m_renderTarget.Reset();
}

void MainWindow::ConfigureWindowAppearance() {
    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));

    DWORD cornerPref = DwmCornerRound;
    DwmSetWindowAttribute(m_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));

    COLORREF borderColor = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_BORDER_COLOR, &borderColor, sizeof(borderColor));

    MARGINS margins = {-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(m_hwnd, &margins);

    if (!IsWindowsTransparencyEnabled()) {
        DWORD noneBackdrop = DwmBackdropNone;
        DwmSetWindowAttribute(m_hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &noneBackdrop, sizeof(noneBackdrop));
        m_backdropEnabled = false;
        return;
    }

    DWORD backdrop = DwmBackdropTransientWindow;
    const HRESULT hr = DwmSetWindowAttribute(m_hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    m_backdropEnabled = SUCCEEDED(hr);
    if (!m_backdropEnabled) {
        m_backdropEnabled = EnableWindows10AcrylicFallback(m_hwnd);
    }
}

void MainWindow::CenterWindowOnActiveMonitor() {
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(monitor, &mi);

    const int widthPx = MulDiv(static_cast<int>(kLogicalWidth), static_cast<int>(m_dpi), 96);
    const int heightPx = MulDiv(static_cast<int>(kLogicalHeight), static_cast<int>(m_dpi), 96);

    const RECT& work = mi.rcWork;
    const int x = work.left + ((work.right - work.left) - widthPx) / 2;
    const int y = work.top + ((work.bottom - work.top) - heightPx) / 2;

    SetWindowPos(m_hwnd, HWND_TOP, x, y, widthPx, heightPx, SWP_NOACTIVATE);
}

HICON MainWindow::CreatePercentIcon(uint32_t percent) const {
    const int size = std::max(16, GetSystemMetricsForDpi(SM_CXSMICON, m_dpi));
    if (percent > 100) percent = 100;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    if (!screen) return nullptr;
    HDC mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP color = mem ? CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ReleaseDC(nullptr, screen);

    HICON icon = nullptr;
    if (mem && color && bits && mask) {
        HGDIOBJ oldBmp = SelectObject(mem, color);

        // Verde < 60 %, ámbar < 80 %, rojo >= 80 %.
        const COLORREF bg = percent < 60 ? RGB(31, 157, 107) : (percent < 80 ? RGB(204, 128, 4) : RGB(214, 58, 58));
        HBRUSH brush = CreateSolidBrush(bg);
        const RECT full{0, 0, size, size};
        FillRect(mem, &full, brush);
        DeleteObject(brush);

        const wchar_t* label = nullptr;
        wchar_t text[8]{};
        swprintf_s(text, L"%u", percent);
        label = text;
        const int fontPx = static_cast<int>(size * (percent >= 100 ? 0.52 : 0.74));
        HFONT font = CreateFontW(
            -fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        HGDIOBJ oldFont = font ? SelectObject(mem, font) : nullptr;
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, RGB(255, 255, 255));
        RECT r = full;
        DrawTextW(mem, label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        GdiFlush();
        if (oldFont) SelectObject(mem, oldFont);
        if (font) DeleteObject(font);
        SelectObject(mem, oldBmp);

        // GDI no escribe el canal alfa: se deja el icono totalmente opaco.
        auto* px = static_cast<uint32_t*>(bits);
        for (int k = 0; k < size * size; ++k) px[k] |= 0xFF000000u;

        ICONINFO ii{};
        ii.fIcon = TRUE;
        ii.hbmColor = color;
        ii.hbmMask = mask;
        icon = CreateIconIndirect(&ii);
    }

    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    if (mem) DeleteDC(mem);
    return icon;
}

void MainWindow::AddTrayIcon() {
    if (m_trayAdded || !m_hwnd) return;

    HICON dynamicIcon = CreatePercentIcon(m_memStats.usedPercent);
    if (dynamicIcon) {
        if (m_trayIcon) DestroyIcon(m_trayIcon);
        m_trayIcon = dynamicIcon;
        m_trayIconPercent = m_memStats.usedPercent;
    }

    m_nid = {};
    m_nid.cbSize = sizeof(m_nid);
    m_nid.hWnd = m_hwnd;
    m_nid.uID = 1;
    m_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    m_nid.uCallbackMessage = WM_APP_TRAY;
    m_nid.hIcon = m_trayIcon ? m_trayIcon : (m_iconSmall ? m_iconSmall : m_iconLarge);
    swprintf_s(m_nid.szTip, L"System Of Performance - RAM: %u%%", m_memStats.usedPercent);
    m_trayAdded = Shell_NotifyIconW(NIM_ADD, &m_nid) != FALSE;
}

void MainWindow::RemoveTrayIcon() {
    if (!m_trayAdded) return;
    Shell_NotifyIconW(NIM_DELETE, &m_nid);
    m_trayAdded = false;
}

void MainWindow::UpdateTrayTooltip() {
    if (!m_trayAdded) return;
    swprintf_s(m_nid.szTip, L"System Of Performance - RAM: %u%%", m_memStats.usedPercent);
    m_nid.uFlags = NIF_TIP;

    HICON previous = nullptr;
    if (m_memStats.usedPercent != m_trayIconPercent) {
        HICON fresh = CreatePercentIcon(m_memStats.usedPercent);
        if (fresh) {
            previous = m_trayIcon;
            m_trayIcon = fresh;
            m_trayIconPercent = m_memStats.usedPercent;
            m_nid.hIcon = fresh;
            m_nid.uFlags |= NIF_ICON;
        }
    }

    Shell_NotifyIconW(NIM_MODIFY, &m_nid);
    if (previous) DestroyIcon(previous); // seguro: el Shell ya recibió el nuevo
}

void MainWindow::ShowTrayContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, L"Abrir System Of Performance");
    AppendMenuW(menu, MF_STRING, ID_TRAY_FREERAM, L"Liberar RAM y caché ahora");
    AppendMenuW(menu, MF_STRING, ID_TRAY_OPTALL, L"Optimizar Todo");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Salir");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(m_hwnd);
    const UINT cmd = TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        pt.x,
        pt.y,
        0,
        m_hwnd,
        nullptr);
    DestroyMenu(menu);

    switch (cmd) {
        case ID_TRAY_OPEN:
            RestoreFromTray();
            break;
        case ID_TRAY_FREERAM:
            StartTask(OptimizeTask::FreeRam);
            break;
        case ID_TRAY_OPTALL:
            StartTask(OptimizeTask::OptimizeAll);
            break;
        case ID_TRAY_EXIT:
            DestroyWindow(m_hwnd);
            break;
        default:
            break;
    }
}

void MainWindow::MinimizeOrHideToTray() {
    if (m_settings.minimizeToTray) {
        AddTrayIcon();
        ShowWindow(m_hwnd, SW_HIDE);
    } else {
        ShowWindow(m_hwnd, SW_MINIMIZE);
    }
}

void MainWindow::RestoreFromTray() {
    ShowWindow(m_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(m_hwnd);
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

bool MainWindow::Create() {
    if (!CreateDeviceIndependentResources()) return false;

    HINSTANCE hInstance = GetModuleHandleW(nullptr);
    m_iconLarge = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR));
    m_iconSmall = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = MainWindow::WindowProc;
    wc.hInstance = hInstance;
    wc.hIcon = m_iconLarge;
    wc.hIconSm = m_iconSmall;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;

    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    m_hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kWindowClassName,
        L"System Of Performance",
        WS_POPUP | WS_CLIPCHILDREN | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        static_cast<int>(kLogicalWidth),
        static_cast<int>(kLogicalHeight),
        nullptr,
        nullptr,
        hInstance,
        this);

    if (!m_hwnd) return false;

    if (m_iconLarge) SendMessageW(m_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(m_iconLarge));
    if (m_iconSmall) SendMessageW(m_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(m_iconSmall));

    m_dpi = GetDpiForWindow(m_hwnd);
    if (m_dpi == 0) m_dpi = 96;

    ConfigureWindowAppearance();
    CenterWindowOnActiveMonitor();
    UpdateLayout();
    AddTrayIcon();
    SetTimer(m_hwnd, kStatsTimerId, kStatsIntervalMs, nullptr);
    if (m_settings.showFpsOverlay) {
        CreateFpsOverlayWindowIfNeeded();
        UpdateFpsOverlay();
        SetTimer(m_hwnd, kFpsTimerId, kFpsIntervalMs, nullptr);
    }
    if (m_settings.shutdownProtectionEnabled) {
        m_shutdownBlockReasonSet =
            ShutdownBlockReasonCreate(m_hwnd, L"Protección de apagado activada en System Of Performance.") != FALSE;
    }

    return true;
}

void MainWindow::Show(bool startMinimized) {
    if (startMinimized) {
        ShowWindow(m_hwnd, SW_HIDE);
    } else {
        ShowWindow(m_hwnd, SW_SHOWNORMAL);
        UpdateWindow(m_hwnd);
        SetForegroundWindow(m_hwnd);
    }
}

int MainWindow::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void MainWindow::UpdateLayout() {
    const float w = kLogicalWidth;
    const float h = kLogicalHeight;

    m_closeRect = D2D1::RectF(w - 22.0f - 32.0f, 22.0f, w - 22.0f, 22.0f + 32.0f);
    m_minimizeRect = D2D1::RectF(m_closeRect.left - 8.0f - 32.0f, 22.0f, m_closeRect.left - 8.0f, 22.0f + 32.0f);

    const float padX = 28.0f;
    const float gridTop = 94.0f;
    const float gap = 14.0f;
    const float cardW = (w - padX * 2.0f - gap) * 0.5f;
    const float cardH = 116.0f;

    for (int i = 0; i < 4; ++i) {
        const int col = i % 2;
        const int row = i / 2;
        const float left = padX + col * (cardW + gap);
        const float top = gridTop + row * (cardH + gap);
        m_cards[i].rect = D2D1::RectF(left, top, left + cardW, top + cardH);
    }

    const float extraTop = gridTop + 2.0f * (cardH + gap);
    const float extraH = 54.0f;
    m_optimizeAllRect = D2D1::RectF(padX, extraTop, padX + cardW, extraTop + extraH);
    m_paypalRect = D2D1::RectF(padX + cardW + gap, extraTop, padX + cardW * 2.0f + gap, extraTop + extraH);

    const float extraTop2 = extraTop + extraH + gap;
    m_closeAppsRect = D2D1::RectF(padX, extraTop2, padX + cardW * 2.0f + gap, extraTop2 + extraH);

    // Control del equipo: Apagar, Reiniciar, Cambiar de usuario y Protección de apagado.
    const float powerTop = extraTop2 + extraH + gap;
    const float powerTop2 = powerTop + extraH + gap;
    m_shutdownRect = D2D1::RectF(padX, powerTop, padX + cardW, powerTop + extraH);
    m_restartRect = D2D1::RectF(padX + cardW + gap, powerTop, padX + cardW * 2.0f + gap, powerTop + extraH);
    m_switchUserRect = D2D1::RectF(padX, powerTop2, padX + cardW, powerTop2 + extraH);
    m_shutdownProtectionRect = D2D1::RectF(padX + cardW + gap, powerTop2, padX + cardW * 2.0f + gap, powerTop2 + extraH);

    const float footerTop = h - 86.0f;
    m_settingsRect = D2D1::RectF(padX, footerTop + 5.0f, padX + 188.0f, footerTop + 37.0f);
    m_exitRect = D2D1::RectF(w - padX - 104.0f, footerTop + 5.0f, w - padX, footerTop + 37.0f);

    // Settings view rows (y = 102..386)
    const float rowH = 62.0f;
    const float rowGap = 12.0f;
    const float rowR = w - padX;
    const float toggleW = 46.0f;
    const float toggleH = 24.0f;

    auto rowTop = [&](int idx) { return 102.0f + idx * (rowH + rowGap); };

    m_toggleStartupRect = D2D1::RectF(rowR - 18.0f - toggleW, rowTop(0) + (rowH - toggleH) * 0.5f, rowR - 18.0f, rowTop(0) + (rowH + toggleH) * 0.5f);
    m_toggleTrayRect = D2D1::RectF(rowR - 18.0f - toggleW, rowTop(1) + (rowH - toggleH) * 0.5f, rowR - 18.0f, rowTop(1) + (rowH + toggleH) * 0.5f);

    const float stepW = 28.0f;
    const float stepH = 26.0f;
    m_toggleThreshRect = D2D1::RectF(rowR - 18.0f - toggleW, rowTop(2) + (rowH - toggleH) * 0.5f, rowR - 18.0f, rowTop(2) + (rowH + toggleH) * 0.5f);
    m_threshPlusRect = D2D1::RectF(m_toggleThreshRect.left - 14.0f - stepW, rowTop(2) + (rowH - stepH) * 0.5f, m_toggleThreshRect.left - 14.0f, rowTop(2) + (rowH + stepH) * 0.5f);
    m_threshMinusRect = D2D1::RectF(m_threshPlusRect.left - 54.0f - stepW, rowTop(2) + (rowH - stepH) * 0.5f, m_threshPlusRect.left - 54.0f, rowTop(2) + (rowH + stepH) * 0.5f);

    m_toggleIntervalRect = D2D1::RectF(rowR - 18.0f - toggleW, rowTop(3) + (rowH - toggleH) * 0.5f, rowR - 18.0f, rowTop(3) + (rowH + toggleH) * 0.5f);
    m_intervalPlusRect = D2D1::RectF(m_toggleIntervalRect.left - 14.0f - stepW, rowTop(3) + (rowH - stepH) * 0.5f, m_toggleIntervalRect.left - 14.0f, rowTop(3) + (rowH + stepH) * 0.5f);
    m_intervalMinusRect = D2D1::RectF(m_intervalPlusRect.left - 62.0f - stepW, rowTop(3) + (rowH - stepH) * 0.5f, m_intervalPlusRect.left - 62.0f, rowTop(3) + (rowH + stepH) * 0.5f);

    // Row 4: Liberar espacio en disco (selector de unidad + botón "Limpiar")
    const float cleanupW = 78.0f;
    m_diskCleanupRect = D2D1::RectF(rowR - 18.0f - cleanupW, rowTop(4) + (rowH - stepH) * 0.5f, rowR - 18.0f, rowTop(4) + (rowH + stepH) * 0.5f);
    m_diskDrivePlusRect = D2D1::RectF(m_diskCleanupRect.left - 14.0f - stepW, rowTop(4) + (rowH - stepH) * 0.5f, m_diskCleanupRect.left - 14.0f, rowTop(4) + (rowH + stepH) * 0.5f);
    m_diskDriveMinusRect = D2D1::RectF(m_diskDrivePlusRect.left - 46.0f - stepW, rowTop(4) + (rowH - stepH) * 0.5f, m_diskDrivePlusRect.left - 46.0f, rowTop(4) + (rowH + stepH) * 0.5f);

    // Row 5: Mostrar FPS en pantalla
    m_toggleFpsRect = D2D1::RectF(rowR - 18.0f - toggleW, rowTop(5) + (rowH - toggleH) * 0.5f, rowR - 18.0f, rowTop(5) + (rowH + toggleH) * 0.5f);

    m_settingsBackRect = D2D1::RectF((w - 200.0f) * 0.5f, h - 92.0f, (w + 200.0f) * 0.5f, h - 54.0f);
}

D2D1_POINT_2F MainWindow::ClientToDip(int xPx, int yPx) const {
    const float scale = 96.0f / static_cast<float>(m_dpi);
    return D2D1::Point2F(static_cast<float>(xPx) * scale, static_cast<float>(yPx) * scale);
}

MainWindow::HitTarget MainWindow::HitTestDip(float xDip, float yDip) const {
    if (PointInRect(m_closeRect, xDip, yDip)) return HitTarget::CloseButton;
    if (PointInRect(m_minimizeRect, xDip, yDip)) return HitTarget::MinimizeButton;

    if (m_settingsOpen) {
        if (PointInRect(m_toggleStartupRect, xDip, yDip)) return HitTarget::ToggleStartWithWindows;
        if (PointInRect(m_toggleTrayRect, xDip, yDip)) return HitTarget::ToggleMinimizeToTray;
        if (PointInRect(m_toggleThreshRect, xDip, yDip)) return HitTarget::ToggleThreshold;
        if (PointInRect(m_threshMinusRect, xDip, yDip)) return HitTarget::ThresholdMinus;
        if (PointInRect(m_threshPlusRect, xDip, yDip)) return HitTarget::ThresholdPlus;
        if (PointInRect(m_toggleIntervalRect, xDip, yDip)) return HitTarget::ToggleInterval;
        if (PointInRect(m_intervalMinusRect, xDip, yDip)) return HitTarget::IntervalMinus;
        if (PointInRect(m_intervalPlusRect, xDip, yDip)) return HitTarget::IntervalPlus;
        if (PointInRect(m_diskDriveMinusRect, xDip, yDip)) return HitTarget::DiskDriveMinus;
        if (PointInRect(m_diskDrivePlusRect, xDip, yDip)) return HitTarget::DiskDrivePlus;
        if (PointInRect(m_diskCleanupRect, xDip, yDip)) return HitTarget::DiskCleanupButton;
        if (PointInRect(m_toggleFpsRect, xDip, yDip)) return HitTarget::ToggleShowFps;
        if (PointInRect(m_settingsBackRect, xDip, yDip)) return HitTarget::SettingsBackButton;
        return HitTarget::DragArea;
    }

    for (int i = 0; i < 4; ++i) {
        if (PointInRect(m_cards[i].rect, xDip, yDip)) {
            return static_cast<HitTarget>(static_cast<int>(HitTarget::Card0) + i);
        }
    }

    if (PointInRect(m_optimizeAllRect, xDip, yDip)) return HitTarget::OptimizeAllButton;
    if (PointInRect(m_paypalRect, xDip, yDip)) return HitTarget::PaypalButton;
    if (PointInRect(m_closeAppsRect, xDip, yDip)) return HitTarget::CloseAppsButton;
    if (PointInRect(m_shutdownRect, xDip, yDip)) return HitTarget::ShutdownButton;
    if (PointInRect(m_restartRect, xDip, yDip)) return HitTarget::RestartButton;
    if (PointInRect(m_switchUserRect, xDip, yDip)) return HitTarget::SwitchUserButton;
    if (PointInRect(m_shutdownProtectionRect, xDip, yDip)) return HitTarget::ToggleShutdownProtection;
    if (PointInRect(m_settingsRect, xDip, yDip)) return HitTarget::SettingsButton;
    if (PointInRect(m_exitRect, xDip, yDip)) return HitTarget::ExitButton;

    return HitTarget::DragArea;
}

void MainWindow::StartAnimationTimer() {
    if (!m_animating && m_hwnd) {
        SetTimer(m_hwnd, kAnimTimerId, kAnimIntervalMs, nullptr);
        m_animating = true;
    }
}

void MainWindow::OnAnimTimer() {
    bool changed = false;

    for (int i = 0; i < 4; ++i) {
        const auto cardTarget = static_cast<HitTarget>(static_cast<int>(HitTarget::Card0) + i);
        const bool hov = (!m_settingsOpen && m_hovered == cardTarget);
        const bool prs = (hov && m_pressed == cardTarget);
        changed |= StepValue(m_cards[i].hoverAnim, hov ? 1.0f : 0.0f, 0.25f);
        changed |= StepValue(m_cards[i].pressAnim, prs ? 1.0f : 0.0f, 0.35f);
    }

    const bool optHov = (!m_settingsOpen && m_hovered == HitTarget::OptimizeAllButton);
    changed |= StepValue(m_optAllHoverAnim, optHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_optAllPressAnim, (optHov && m_pressed == HitTarget::OptimizeAllButton) ? 1.0f : 0.0f, 0.35f);

    const bool ppHov = (!m_settingsOpen && m_hovered == HitTarget::PaypalButton);
    changed |= StepValue(m_paypalHoverAnim, ppHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_paypalPressAnim, (ppHov && m_pressed == HitTarget::PaypalButton) ? 1.0f : 0.0f, 0.35f);

    const bool caHov = (!m_settingsOpen && m_hovered == HitTarget::CloseAppsButton);
    changed |= StepValue(m_closeAppsHoverAnim, caHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_closeAppsPressAnim, (caHov && m_pressed == HitTarget::CloseAppsButton) ? 1.0f : 0.0f, 0.35f);

    const bool shHov = (!m_settingsOpen && m_hovered == HitTarget::ShutdownButton);
    changed |= StepValue(m_shutdownHoverAnim, shHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_shutdownPressAnim, (shHov && m_pressed == HitTarget::ShutdownButton) ? 1.0f : 0.0f, 0.35f);

    const bool rsHov = (!m_settingsOpen && m_hovered == HitTarget::RestartButton);
    changed |= StepValue(m_restartHoverAnim, rsHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_restartPressAnim, (rsHov && m_pressed == HitTarget::RestartButton) ? 1.0f : 0.0f, 0.35f);

    const bool suHov = (!m_settingsOpen && m_hovered == HitTarget::SwitchUserButton);
    changed |= StepValue(m_switchUserHoverAnim, suHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_switchUserPressAnim, (suHov && m_pressed == HitTarget::SwitchUserButton) ? 1.0f : 0.0f, 0.35f);

    const bool spHov = (!m_settingsOpen && m_hovered == HitTarget::ToggleShutdownProtection);
    changed |= StepValue(m_shutdownProtectionHoverAnim, spHov ? 1.0f : 0.0f, 0.25f);
    changed |= StepValue(m_shutdownProtectionPressAnim, (spHov && m_pressed == HitTarget::ToggleShutdownProtection) ? 1.0f : 0.0f, 0.35f);

    if (m_toastTargetAlpha > 0.5f && GetTickCount64() >= m_toastHideAtMs) {
        m_toastTargetAlpha = 0.0f;
    }
    changed |= StepValue(m_toastAlpha, m_toastTargetAlpha, 0.16f);

    changed |= StepValue(m_minHoverAnim, m_hovered == HitTarget::MinimizeButton ? 1.0f : 0.0f, 0.28f);
    changed |= StepValue(m_closeHoverAnim, m_hovered == HitTarget::CloseButton ? 1.0f : 0.0f, 0.28f);
    changed |= StepValue(m_settingsHoverAnim, m_hovered == HitTarget::SettingsButton ? 1.0f : 0.0f, 0.28f);
    changed |= StepValue(m_exitHoverAnim, m_hovered == HitTarget::ExitButton ? 1.0f : 0.0f, 0.28f);
    changed |= StepValue(m_settingsBackHoverAnim, m_hovered == HitTarget::SettingsBackButton ? 1.0f : 0.0f, 0.28f);
    changed |= StepValue(m_settingsAnim, m_settingsOpen ? 1.0f : 0.0f, 0.26f);

    float targetProg = 0.0f;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        targetProg = m_taskProgress;
    }
    changed |= StepValue(m_progressDisplay, targetProg, 0.16f);

    if (m_taskRunning.load()) {
        m_shimmerPhase += 0.032f;
        if (m_shimmerPhase > 1.0f) {
            m_shimmerPhase -= 1.0f;
        }
        changed = true;
    } else if (m_shimmerPhase != 0.0f) {
        m_shimmerPhase = 0.0f;
        changed = true;
    }

    if (changed) {
        InvalidateRect(m_hwnd, nullptr, FALSE);
    } else {
        KillTimer(m_hwnd, kAnimTimerId);
        m_animating = false;
    }
}

void MainWindow::OnStatsTimer() {
    m_memStats = GetMemoryStats();
    UpdateTrayTooltip();

    if (!m_taskRunning.load()) {
        const uint64_t now = GetTickCount64();
        bool triggered = false;

        if (m_settings.autoCleanOnThreshold &&
            static_cast<int>(m_memStats.usedPercent) >= m_settings.ramThresholdPercent &&
            (m_lastThresholdCleanTick == 0 || now - m_lastThresholdCleanTick >= 30000ULL)) {
            m_lastThresholdCleanTick = now;
            m_lastIntervalCleanTick = now;
            triggered = true;
            StartTask(OptimizeTask::FreeRam);
        }

        if (!triggered && m_settings.autoCleanIntervalEnabled) {
            const uint64_t intervalMs = static_cast<uint64_t>(m_settings.intervalMinutes) * 60000ULL;
            if (now - m_lastIntervalCleanTick >= intervalMs) {
                m_lastIntervalCleanTick = now;
                StartTask(OptimizeTask::FreeRam);
            }
        }
    }

    if (IsWindowVisible(m_hwnd)) {
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
}

void MainWindow::OnMouseMove(int xPx, int yPx) {
    if (!m_trackingMouse) {
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = m_hwnd;
        TrackMouseEvent(&tme);
        m_trackingMouse = true;
    }

    const D2D1_POINT_2F pt = ClientToDip(xPx, yPx);
    const HitTarget hit = HitTestDip(pt.x, pt.y);
    if (hit != m_hovered) {
        m_hovered = hit;
        StartAnimationTimer();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
}

void MainWindow::OnMouseLeave() {
    m_trackingMouse = false;
    if (m_hovered != HitTarget::None) {
        m_hovered = HitTarget::None;
        StartAnimationTimer();
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
}

void MainWindow::OnLButtonDown(int xPx, int yPx) {
    const D2D1_POINT_2F pt = ClientToDip(xPx, yPx);
    const HitTarget hit = HitTestDip(pt.x, pt.y);

    if (hit == HitTarget::DragArea) {
        ReleaseCapture();
        SendMessageW(m_hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return;
    }

    m_pressed = hit;
    SetCapture(m_hwnd);
    StartAnimationTimer();
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void MainWindow::PersistSettings() {
    SaveAutoSettings(m_settings);
}

void MainWindow::OnLButtonUp(int xPx, int yPx) {
    if (GetCapture() == m_hwnd) {
        ReleaseCapture();
    }

    const D2D1_POINT_2F pt = ClientToDip(xPx, yPx);
    const HitTarget hit = HitTestDip(pt.x, pt.y);
    const HitTarget wasPressed = m_pressed;
    m_pressed = HitTarget::None;
    StartAnimationTimer();

    if (hit != wasPressed) {
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return;
    }

    switch (hit) {
        case HitTarget::MinimizeButton:
            MinimizeOrHideToTray();
            break;

        case HitTarget::CloseButton:
            // Con "minimizar a la bandeja" activo, la X mantiene el programa abierto.
            if (m_settings.minimizeToTray) {
                MinimizeOrHideToTray();
            } else {
                DestroyWindow(m_hwnd);
            }
            break;

        case HitTarget::ExitButton:
            DestroyWindow(m_hwnd);
            break;

        case HitTarget::SettingsButton:
            m_settingsOpen = true;
            StartAnimationTimer();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::SettingsBackButton:
            PersistSettings();
            m_settingsOpen = false;
            StartAnimationTimer();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::ToggleStartWithWindows: {
            const bool wanted = !m_settings.startWithWindows;
            const bool ok = m_dryRun || SetStartWithWindows(wanted);
            if (ok) {
                m_settings.startWithWindows = wanted;
                PersistSettings();
            }
            {
                std::lock_guard<std::mutex> lock(m_stateMutex);
                if (ok) {
                    m_statusMessage = wanted ? L"Iniciará con Windows como administrador."
                                             : L"Ya no iniciará con Windows.";
                    m_statusIsError = false;
                } else {
                    m_statusMessage = L"No se pudo configurar el inicio con Windows.";
                    m_statusIsError = true;
                }
            }
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        }

        case HitTarget::ToggleMinimizeToTray:
            m_settings.minimizeToTray = !m_settings.minimizeToTray;
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::ToggleThreshold:
            m_settings.autoCleanOnThreshold = !m_settings.autoCleanOnThreshold;
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::ThresholdMinus:
            m_settings.ramThresholdPercent = std::max(kMinRamThresholdPercent, m_settings.ramThresholdPercent - 5);
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::ThresholdPlus:
            m_settings.ramThresholdPercent = std::min(kMaxRamThresholdPercent, m_settings.ramThresholdPercent + 5);
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::ToggleInterval:
            m_settings.autoCleanIntervalEnabled = !m_settings.autoCleanIntervalEnabled;
            m_lastIntervalCleanTick = GetTickCount64();
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::IntervalMinus: {
            for (int i = static_cast<int>(kIntervalSteps.size()) - 1; i >= 0; --i) {
                if (kIntervalSteps[i] < m_settings.intervalMinutes) {
                    m_settings.intervalMinutes = kIntervalSteps[i];
                    break;
                }
            }
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        }

        case HitTarget::IntervalPlus: {
            for (int v : kIntervalSteps) {
                if (v > m_settings.intervalMinutes) {
                    m_settings.intervalMinutes = v;
                    break;
                }
            }
            PersistSettings();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        }

        case HitTarget::DiskDriveMinus:
            if (!m_availableDrives.empty()) {
                const int n = static_cast<int>(m_availableDrives.size());
                m_selectedDriveIndex = (m_selectedDriveIndex + n - 1) % n;
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            break;

        case HitTarget::DiskDrivePlus:
            if (!m_availableDrives.empty()) {
                const int n = static_cast<int>(m_availableDrives.size());
                m_selectedDriveIndex = (m_selectedDriveIndex + 1) % n;
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            break;

        case HitTarget::DiskCleanupButton:
            StartTask(OptimizeTask::DiskCleanup);
            break;

        case HitTarget::ToggleShowFps:
            m_settings.showFpsOverlay = !m_settings.showFpsOverlay;
            PersistSettings();
            if (m_settings.showFpsOverlay) {
                fps::Start();
                CreateFpsOverlayWindowIfNeeded();
                UpdateFpsOverlay();
                SetTimer(m_hwnd, kFpsTimerId, kFpsIntervalMs, nullptr);
            } else {
                KillTimer(m_hwnd, kFpsTimerId);
                DestroyFpsOverlayWindow();
                fps::Stop();
            }
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        case HitTarget::Card0:
        case HitTarget::Card1:
        case HitTarget::Card2:
        case HitTarget::Card3: {
            const int idx = static_cast<int>(hit) - static_cast<int>(HitTarget::Card0);
            m_focusedItem = idx;
            StartTask(m_cards[idx].task);
            break;
        }

        case HitTarget::OptimizeAllButton:
            m_focusedItem = 4;
            StartTask(OptimizeTask::OptimizeAll);
            break;

        case HitTarget::PaypalButton:
            m_focusedItem = 5;
            TriggerPaypalDonate();
            break;

        case HitTarget::CloseAppsButton:
            StartTask(OptimizeTask::CloseApps);
            break;

        case HitTarget::ShutdownButton:
            TriggerShutdown();
            break;

        case HitTarget::RestartButton:
            TriggerRestart();
            break;

        case HitTarget::SwitchUserButton:
            TriggerSwitchUser();
            break;

        case HitTarget::ToggleShutdownProtection:
            SetShutdownProtection(!m_settings.shutdownProtectionEnabled);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;

        default:
            break;
    }
}

void MainWindow::OnKeyDown(WPARAM vk) {
    if (m_settingsOpen) {
        if (vk == VK_ESCAPE || vk == VK_RETURN) {
            PersistSettings();
            m_settingsOpen = false;
            StartAnimationTimer();
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
        return;
    }

    switch (vk) {
        case VK_ESCAPE:
            MinimizeOrHideToTray();
            break;
        case VK_LEFT:
            m_focusedItem = (m_focusedItem + 5) % 6;
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        case VK_RIGHT:
        case VK_TAB:
            m_focusedItem = (m_focusedItem + 1) % 6;
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        case VK_UP:
            m_focusedItem = (m_focusedItem + 4) % 6;
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        case VK_DOWN:
            m_focusedItem = (m_focusedItem + 2) % 6;
            InvalidateRect(m_hwnd, nullptr, FALSE);
            break;
        case VK_RETURN:
        case VK_SPACE:
            if (m_focusedItem < 4) {
                StartTask(m_cards[m_focusedItem].task);
            } else if (m_focusedItem == 4) {
                StartTask(OptimizeTask::OptimizeAll);
            } else {
                TriggerPaypalDonate();
            }
            break;
        case '1':
        case VK_NUMPAD1:
            m_focusedItem = 0;
            StartTask(m_cards[0].task);
            break;
        case '2':
        case VK_NUMPAD2:
            m_focusedItem = 1;
            StartTask(m_cards[1].task);
            break;
        case '3':
        case VK_NUMPAD3:
            m_focusedItem = 2;
            StartTask(m_cards[2].task);
            break;
        case '4':
        case VK_NUMPAD4:
            m_focusedItem = 3;
            StartTask(m_cards[3].task);
            break;
        case '5':
        case VK_NUMPAD5:
            m_focusedItem = 4;
            StartTask(OptimizeTask::OptimizeAll);
            break;
        case '6':
        case VK_NUMPAD6:
            m_focusedItem = 5;
            TriggerPaypalDonate();
            break;
        default:
            break;
    }
}

void MainWindow::StartTask(OptimizeTask task) {
    if (m_taskRunning.exchange(true)) {
        return;
    }

    if (m_workerThread.joinable()) {
        m_workerThread.join();
    }

    m_activeTask = task;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_taskProgress = 0.05f;
        m_progressDisplay = 0.0f;
        m_statusMessage = L"Iniciando optimización...";
        m_statusIsError = false;
    }
    StartAnimationTimer();
    InvalidateRect(m_hwnd, nullptr, FALSE);

    HWND targetHwnd = m_hwnd;
    const bool dryRun = m_dryRun;
    const wchar_t driveLetter = (!m_availableDrives.empty())
        ? m_availableDrives[m_selectedDriveIndex]
        : L'C';

    m_workerThread = std::thread([this, targetHwnd, task, dryRun, driveLetter]() {
        const OptimizeResult res = RunOptimizeTask(task, dryRun, driveLetter, [this, targetHwnd](float prog, const std::wstring& text) {
            {
                std::lock_guard<std::mutex> lock(m_stateMutex);
                m_taskProgress = std::clamp(prog, 0.0f, 1.0f);
                m_statusMessage = text;
                m_statusIsError = false;
            }
            PostMessageW(targetHwnd, WM_APP_PROGRESS, 0, 0);
        });

        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_taskProgress = 1.0f;
            m_statusMessage = res.summary;
            m_statusIsError = !res.success;
        }
        m_taskRunning.store(false);
        PostMessageW(targetHwnd, WM_APP_DONE, 0, 0);
    });
}

void MainWindow::TriggerPaypalDonate() {
    constexpr wchar_t kPaypalUrl[] =
        L"https://www.paypal.com/cgi-bin/webscr?cmd=_xclick&business=pedro_1991_g%40hotmail.com&item_name=Apoyo+System+Of+Performance&no_shipping=1&currency_code=USD";

    if (m_dryRun) {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_statusMessage = L"Modo prueba: se abriría PayPal (pedro_1991_g@hotmail.com).";
        m_statusIsError = false;
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return;
    }

    const HINSTANCE res = ShellExecuteW(m_hwnd, L"open", kPaypalUrl, nullptr, nullptr, SW_SHOWNORMAL);
    std::lock_guard<std::mutex> lock(m_stateMutex);
    if (reinterpret_cast<INT_PTR>(res) <= 32) {
        m_statusMessage = L"No se pudo abrir el navegador para PayPal.";
        m_statusIsError = true;
    } else {
        m_statusMessage = L"Abriendo PayPal en tu navegador...";
        m_statusIsError = false;
    }
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void MainWindow::ShowToast(const std::wstring& message, bool isWarning) {
    m_toastMessage = message;
    m_toastIsWarning = isWarning;
    m_toastTargetAlpha = 1.0f;
    m_toastHideAtMs = GetTickCount64() + 4000;
    StartAnimationTimer();
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void MainWindow::TriggerShutdown() {
    if (m_settings.shutdownProtectionEnabled) {
        ShowToast(L"Debes desactivar la protección de apagado para poder apagar el equipo.", true);
        return;
    }

    if (m_dryRun) {
        ShowToast(L"Modo prueba: el equipo se apagaría ahora.", false);
        return;
    }

    EnableShutdownPrivilege();
    // Sin EWX_FORCE: Windows avisa a todas las apps (incluida esta) antes de
    // apagar, igual que un apagado normal desde el menú Inicio.
    if (!ExitWindowsEx(EWX_SHUTDOWN, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED)) {
        ShowToast(L"No se pudo apagar el equipo.", true);
    }
}

void MainWindow::TriggerRestart() {
    if (m_settings.shutdownProtectionEnabled) {
        ShowToast(L"Debes desactivar la protección de apagado para poder reiniciar el equipo.", true);
        return;
    }

    if (m_dryRun) {
        ShowToast(L"Modo prueba: el equipo se reiniciaría ahora.", false);
        return;
    }

    EnableShutdownPrivilege();
    if (!ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED)) {
        ShowToast(L"No se pudo reiniciar el equipo.", true);
    }
}

void MainWindow::TriggerSwitchUser() {
    if (m_dryRun) {
        ShowToast(L"Modo prueba: se abriría la pantalla para cambiar de usuario.", false);
        return;
    }

    // No hay una API pública dedicada a "cambiar de usuario": se usa el mismo
    // mecanismo que el bloqueo de sesión (LockWorkStation). Si el cambio rápido
    // de usuario está activado en Windows, desde esa pantalla aparece la opción
    // de entrar con otra cuenta sin cerrar la sesión actual.
    if (!LockWorkStation()) {
        ShowToast(L"No se pudo cambiar de usuario.", true);
    }
}

void MainWindow::SetShutdownProtection(bool enabled) {
    m_settings.shutdownProtectionEnabled = enabled;
    PersistSettings();

    if (enabled) {
        if (!m_shutdownBlockReasonSet) {
            m_shutdownBlockReasonSet =
                ShutdownBlockReasonCreate(m_hwnd, L"Protección de apagado activada en System Of Performance.") != FALSE;
        }
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_statusMessage = L"Protección de apagado activada: no se podrá apagar ni reiniciar el equipo.";
        m_statusIsError = false;
    } else {
        if (m_shutdownBlockReasonSet) {
            ShutdownBlockReasonDestroy(m_hwnd);
            m_shutdownBlockReasonSet = false;
        }
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_statusMessage = L"Protección de apagado desactivada.";
        m_statusIsError = false;
    }
}

void MainWindow::DrawBackgroundAndBorder(float width, float height) {
    if (m_backdropEnabled) {
        m_renderTarget->Clear(D2D1::ColorF(0.06f, 0.08f, 0.13f, 0.12f));
    } else {
        m_renderTarget->Clear(D2D1::ColorF(0.075f, 0.088f, 0.125f, 0.96f));
    }

    if (m_glassSheenBrush) {
        m_renderTarget->FillRectangle(D2D1::RectF(0.0f, 0.0f, width, height), m_glassSheenBrush.Get());
    }

    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.06f : 0.035f));
    m_renderTarget->FillRectangle(D2D1::RectF(0.0f, 0.0f, width, 78.0f), m_brush.Get());

    const D2D1_ROUNDED_RECT borderRect = D2D1::RoundedRect(
        D2D1::RectF(0.5f, 0.5f, width - 0.5f, height - 0.5f), 12.0f, 12.0f);
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.34f : 0.20f));
    m_renderTarget->DrawRoundedRectangle(borderRect, m_brush.Get(), 1.1f);

    const D2D1_ROUNDED_RECT innerRim = D2D1::RoundedRect(
        D2D1::RectF(1.5f, 1.5f, width - 1.5f, height - 1.5f), 11.0f, 11.0f);
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.10f : 0.05f));
    m_renderTarget->DrawRoundedRectangle(innerRim, m_brush.Get(), 1.0f);

    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.45f : 0.28f));
    m_renderTarget->DrawLine(D2D1::Point2F(16.0f, 1.0f), D2D1::Point2F(width - 16.0f, 1.0f), m_brush.Get(), 1.2f);
}

void MainWindow::DrawHeader(float width) {
    const D2D1_RECT_F iconRect = D2D1::RectF(28.0f, 20.0f, 70.0f, 62.0f);
    if (m_appIconBitmap) {
        m_renderTarget->DrawBitmap(m_appIconBitmap.Get(), iconRect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    const std::wstring title = m_settingsOpen ? L"Configuración de Auto-RAM" : L"System Of Performance";
    m_brush->SetColor(D2D1::ColorF(0.96f, 0.97f, 0.99f, 1.0f));
    m_renderTarget->DrawTextW(
        title.c_str(),
        static_cast<UINT32>(title.size()),
        m_titleFormat.Get(),
        D2D1::RectF(82.0f, 18.0f, width - 110.0f, 44.0f),
        m_brush.Get());

    const uint64_t usedBytes = m_memStats.totalBytes > m_memStats.availBytes
        ? (m_memStats.totalBytes - m_memStats.availBytes) : 0;

    std::wstring subtitle = m_sessionInfo.computerName +
        L"  •  RAM: " + std::to_wstring(m_memStats.usedPercent) + L"% (" +
        FormatGB(usedBytes) + L"/" + FormatGB(m_memStats.totalBytes) + L" GB)";
    if (m_sessionInfo.isAdmin) {
        subtitle += L"  •  Admin";
    }
    if (m_dryRun) {
        subtitle += L"  •  Prueba";
    }

    m_brush->SetColor(D2D1::ColorF(0.72f, 0.78f, 0.88f, 1.0f));
    m_renderTarget->DrawTextW(
        subtitle.c_str(),
        static_cast<UINT32>(subtitle.size()),
        m_subtitleFormat.Get(),
        D2D1::RectF(82.0f, 44.0f, width - 110.0f, 66.0f),
        m_brush.Get());

    DrawHeaderButtons();

    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f));
    m_renderTarget->DrawLine(D2D1::Point2F(28.0f, 78.0f), D2D1::Point2F(width - 28.0f, 78.0f), m_brush.Get(), 1.0f);
}

void MainWindow::DrawHeaderButtons() {
    // Minimize to tray button (—)
    {
        const float cx = (m_minimizeRect.left + m_minimizeRect.right) * 0.5f;
        const float cy = (m_minimizeRect.top + m_minimizeRect.bottom) * 0.5f;
        if (m_minHoverAnim > 0.01f) {
            m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * m_minHoverAnim));
            m_renderTarget->FillRoundedRectangle(D2D1::RoundedRect(m_minimizeRect, 8.0f, 8.0f), m_brush.Get());
        }
        m_brush->SetColor(LerpColor(D2D1::ColorF(0.76f, 0.81f, 0.89f, 0.92f), D2D1::ColorF(1, 1, 1, 1), m_minHoverAnim));
        m_renderTarget->DrawLine(D2D1::Point2F(cx - 5.5f, cy + 2.0f), D2D1::Point2F(cx + 5.5f, cy + 2.0f), m_brush.Get(), 1.6f);
    }

    // Close button (×)
    {
        const float cx = (m_closeRect.left + m_closeRect.right) * 0.5f;
        const float cy = (m_closeRect.top + m_closeRect.bottom) * 0.5f;
        if (m_closeHoverAnim > 0.01f) {
            m_brush->SetColor(D2D1::ColorF(0.95f, 0.30f, 0.30f, 0.32f * m_closeHoverAnim));
            m_renderTarget->FillRoundedRectangle(D2D1::RoundedRect(m_closeRect, 8.0f, 8.0f), m_brush.Get());
        }
        m_brush->SetColor(LerpColor(D2D1::ColorF(0.76f, 0.81f, 0.89f, 0.92f), D2D1::ColorF(1, 1, 1, 1), m_closeHoverAnim));
        const float d = 5.0f;
        m_renderTarget->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx + d, cy + d), m_brush.Get(), 1.6f);
        m_renderTarget->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx - d, cy + d), m_brush.Get(), 1.6f);
    }
}

void MainWindow::DrawCardIcon(OptimizeTask task, D2D1_RECT_F bounds, D2D1_COLOR_F color, float alpha) {
    const float cx = (bounds.left + bounds.right) * 0.5f;
    const float cy = (bounds.top + bounds.bottom) * 0.5f;
    const float r = std::min(bounds.right - bounds.left, bounds.bottom - bounds.top) * 0.34f;

    m_brush->SetColor(WithAlpha(color, alpha));

    switch (task) {
        case OptimizeTask::FreeRam: {
            const D2D1_ROUNDED_RECT chip = D2D1::RoundedRect(
                D2D1::RectF(cx - r * 0.78f, cy - r * 0.78f, cx + r * 0.78f, cy + r * 0.78f), 3.0f, 3.0f);
            m_renderTarget->DrawRoundedRectangle(chip, m_brush.Get(), 1.8f);
            for (float offset : {-r * 0.36f, r * 0.36f}) {
                m_renderTarget->DrawLine(D2D1::Point2F(cx + offset, cy - r * 1.05f), D2D1::Point2F(cx + offset, cy - r * 0.78f), m_brush.Get(), 1.6f);
                m_renderTarget->DrawLine(D2D1::Point2F(cx + offset, cy + r * 0.78f), D2D1::Point2F(cx + offset, cy + r * 1.05f), m_brush.Get(), 1.6f);
                m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 1.05f, cy + offset), D2D1::Point2F(cx - r * 0.78f, cy + offset), m_brush.Get(), 1.6f);
                m_renderTarget->DrawLine(D2D1::Point2F(cx + r * 0.78f, cy + offset), D2D1::Point2F(cx + r * 1.05f, cy + offset), m_brush.Get(), 1.6f);
            }
            m_renderTarget->FillRectangle(D2D1::RectF(cx - r * 0.28f, cy - r * 0.28f, cx + r * 0.28f, cy + r * 0.28f), m_brush.Get());
            break;
        }

        case OptimizeTask::CleanTempFiles: {
            const D2D1_ROUNDED_RECT box = D2D1::RoundedRect(
                D2D1::RectF(cx - r * 0.72f, cy - r * 0.55f, cx + r * 0.72f, cy + r * 0.92f), 2.5f, 2.5f);
            m_renderTarget->DrawRoundedRectangle(box, m_brush.Get(), 1.8f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.95f, cy - r * 0.55f), D2D1::Point2F(cx + r * 0.95f, cy - r * 0.55f), m_brush.Get(), 1.8f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.30f, cy - r * 0.85f), D2D1::Point2F(cx + r * 0.30f, cy - r * 0.85f), m_brush.Get(), 1.8f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.28f, cy - r * 0.15f), D2D1::Point2F(cx - r * 0.28f, cy + r * 0.55f), m_brush.Get(), 1.6f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx + r * 0.28f, cy - r * 0.15f), D2D1::Point2F(cx + r * 0.28f, cy + r * 0.55f), m_brush.Get(), 1.6f);
            break;
        }

        case OptimizeTask::CleanAutoStart: {
            Microsoft::WRL::ComPtr<ID2D1PathGeometry> shield;
            if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(shield.GetAddressOf()))) {
                Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(shield->Open(sink.GetAddressOf()))) {
                    sink->BeginFigure(D2D1::Point2F(cx, cy - r * 0.98f), D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(cx + r * 0.82f, cy - r * 0.62f));
                    sink->AddLine(D2D1::Point2F(cx + r * 0.70f, cy + r * 0.32f));
                    sink->AddLine(D2D1::Point2F(cx, cy + r * 0.98f));
                    sink->AddLine(D2D1::Point2F(cx - r * 0.70f, cy + r * 0.32f));
                    sink->AddLine(D2D1::Point2F(cx - r * 0.82f, cy - r * 0.62f));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    m_renderTarget->DrawGeometry(shield.Get(), m_brush.Get(), 1.8f);
                }
            }
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.32f, cy + r * 0.05f), D2D1::Point2F(cx - r * 0.05f, cy + r * 0.34f), m_brush.Get(), 1.8f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.05f, cy + r * 0.34f), D2D1::Point2F(cx + r * 0.38f, cy - r * 0.25f), m_brush.Get(), 1.8f);
            break;
        }

        case OptimizeTask::CleanEventLogs:
        case OptimizeTask::OptimizeExplorer:
        case OptimizeTask::OptimizeAll: {
            const D2D1_ROUNDED_RECT doc = D2D1::RoundedRect(
                D2D1::RectF(cx - r * 0.72f, cy - r * 0.92f, cx + r * 0.72f, cy + r * 0.92f), 3.0f, 3.0f);
            m_renderTarget->DrawRoundedRectangle(doc, m_brush.Get(), 1.8f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.40f, cy - r * 0.38f), D2D1::Point2F(cx + r * 0.40f, cy - r * 0.38f), m_brush.Get(), 1.6f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.40f, cy + r * 0.02f), D2D1::Point2F(cx + r * 0.40f, cy + r * 0.02f), m_brush.Get(), 1.6f);
            m_renderTarget->DrawLine(D2D1::Point2F(cx - r * 0.40f, cy + r * 0.42f), D2D1::Point2F(cx + r * 0.16f, cy + r * 0.42f), m_brush.Get(), 1.6f);
            break;
        }
    }
}

void MainWindow::DrawActionCard(const ActionCard& card, int index, float alpha) {
    const float hover = card.hoverAnim;
    const float press = card.pressAnim;
    const bool focused = (m_focusedItem == index);

    D2D1_RECT_F r = card.rect;
    const float inset = press * 1.5f;
    r.left += inset;
    r.top += inset;
    r.right -= inset;
    r.bottom -= inset;

    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 12.0f, 12.0f);

    const D2D1_COLOR_F baseFill = D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.085f : 0.065f);
    const D2D1_COLOR_F hoverFill = D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.175f : 0.135f);
    D2D1_COLOR_F fill = LerpColor(baseFill, hoverFill, hover);
    if (press > 0.01f) {
        fill = LerpColor(fill, WithAlpha(card.accentColor, 0.22f), press);
    }
    m_brush->SetColor(WithAlpha(fill, alpha));
    m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());

    if (hover > 0.01f) {
        m_brush->SetColor(WithAlpha(card.accentColor, 0.11f * hover * alpha));
        m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
    }

    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.24f + 0.18f * hover) * alpha));
    m_renderTarget->DrawLine(
        D2D1::Point2F(r.left + 12.0f, r.top + 1.0f),
        D2D1::Point2F(r.right - 12.0f, r.top + 1.0f),
        m_brush.Get(),
        1.1f);

    const D2D1_COLOR_F idleBorder = D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.22f : 0.15f);
    const float highlightAmt = std::max(hover, focused ? 0.70f : 0.0f);
    const D2D1_COLOR_F borderColor = LerpColor(idleBorder, WithAlpha(card.accentColor, 0.92f), highlightAmt);
    m_brush->SetColor(WithAlpha(borderColor, alpha));
    m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), focused || hover > 0.2f ? 1.5f : 1.0f);

    const D2D1_RECT_F iconBox = D2D1::RectF(r.left + 16.0f, r.top + 14.0f, r.left + 58.0f, r.top + 56.0f);
    const D2D1_ROUNDED_RECT iconRR = D2D1::RoundedRect(iconBox, 10.0f, 10.0f);
    m_brush->SetColor(WithAlpha(card.accentColor, (0.15f + 0.12f * hover) * alpha));
    m_renderTarget->FillRoundedRectangle(iconRR, m_brush.Get());
    m_brush->SetColor(WithAlpha(card.accentColor, (0.34f + 0.38f * hover) * alpha));
    m_renderTarget->DrawRoundedRectangle(iconRR, m_brush.Get(), 1.0f);

    DrawCardIcon(card.task, iconBox, card.accentColor, alpha);

    const D2D1_RECT_F keyRect = D2D1::RectF(r.right - 34.0f, r.top + 14.0f, r.right - 14.0f, r.top + 34.0f);
    const D2D1_ROUNDED_RECT keyRR = D2D1::RoundedRect(keyRect, 5.0f, 5.0f);
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.06f + 0.06f * hover) * alpha));
    m_renderTarget->FillRoundedRectangle(keyRR, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(0.78f, 0.83f, 0.90f, 0.80f * alpha));
    m_renderTarget->DrawTextW(card.hotkeyLabel, 1, m_badgeFormat.Get(), keyRect, m_brush.Get());

    m_brush->SetColor(D2D1::ColorF(0.96f, 0.97f, 0.99f, alpha));
    m_renderTarget->DrawTextW(
        card.title,
        static_cast<UINT32>(wcslen(card.title)),
        m_cardTitleFormat.Get(),
        D2D1::RectF(r.left + 16.0f, r.top + 65.0f, r.right - 14.0f, r.top + 87.0f),
        m_brush.Get());

    m_brush->SetColor(D2D1::ColorF(0.70f, 0.76f, 0.86f, alpha));
    m_renderTarget->DrawTextW(
        card.subtitle,
        static_cast<UINT32>(wcslen(card.subtitle)),
        m_cardSubFormat.Get(),
        D2D1::RectF(r.left + 16.0f, r.top + 88.0f, r.right - 14.0f, r.bottom - 8.0f),
        m_brush.Get());
}

void MainWindow::DrawMainGrid(float alpha) {
    if (alpha <= 0.01f) return;
    for (int i = 0; i < 4; ++i) {
        DrawActionCard(m_cards[i], i, alpha);
    }
}

void MainWindow::DrawExtraActionIcon(int iconKind, D2D1_RECT_F bounds, D2D1_COLOR_F color, float alpha) {
    const float cx = (bounds.left + bounds.right) * 0.5f;
    const float cy = (bounds.top + bounds.bottom) * 0.5f;
    const float r = std::min(bounds.right - bounds.left, bounds.bottom - bounds.top) * 0.34f;

    m_brush->SetColor(WithAlpha(color, alpha));

    if (iconKind == 2) {
        // X: cierra programas abiertos
        m_renderTarget->DrawLine(
            D2D1::Point2F(cx - r * 0.75f, cy - r * 0.75f),
            D2D1::Point2F(cx + r * 0.75f, cy + r * 0.75f),
            m_brush.Get(), 2.2f);
        m_renderTarget->DrawLine(
            D2D1::Point2F(cx + r * 0.75f, cy - r * 0.75f),
            D2D1::Point2F(cx - r * 0.75f, cy + r * 0.75f),
            m_brush.Get(), 2.2f);
    } else if (iconKind == 0) {
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> bolt;
        if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(bolt.GetAddressOf()))) {
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(bolt->Open(sink.GetAddressOf()))) {
                sink->BeginFigure(D2D1::Point2F(cx + r * 0.15f, cy - r * 0.98f), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddLine(D2D1::Point2F(cx - r * 0.65f, cy + r * 0.08f));
                sink->AddLine(D2D1::Point2F(cx - r * 0.05f, cy + r * 0.08f));
                sink->AddLine(D2D1::Point2F(cx - r * 0.20f, cy + r * 0.98f));
                sink->AddLine(D2D1::Point2F(cx + r * 0.65f, cy - r * 0.10f));
                sink->AddLine(D2D1::Point2F(cx + r * 0.05f, cy - r * 0.10f));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                m_renderTarget->DrawGeometry(bolt.Get(), m_brush.Get(), 1.8f);
            }
        }
    } else if (iconKind == 1) {
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> heart;
        if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(heart.GetAddressOf()))) {
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(heart->Open(sink.GetAddressOf()))) {
                sink->BeginFigure(D2D1::Point2F(cx, cy + r * 0.92f), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddBezier(D2D1::BezierSegment(
                    D2D1::Point2F(cx - r * 1.18f, cy + r * 0.18f),
                    D2D1::Point2F(cx - r * 1.05f, cy - r * 0.92f),
                    D2D1::Point2F(cx, cy - r * 0.28f)));
                sink->AddBezier(D2D1::BezierSegment(
                    D2D1::Point2F(cx + r * 1.05f, cy - r * 0.92f),
                    D2D1::Point2F(cx + r * 1.18f, cy + r * 0.18f),
                    D2D1::Point2F(cx, cy + r * 0.92f)));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                m_renderTarget->DrawGeometry(heart.Get(), m_brush.Get(), 1.8f);
            }
        }
    } else if (iconKind == 3) {
        // Apagar: símbolo de encendido (círculo + línea vertical).
        m_renderTarget->DrawEllipse(
            D2D1::Ellipse(D2D1::Point2F(cx, cy + r * 0.08f), r * 0.72f, r * 0.72f), m_brush.Get(), 1.9f);
        m_renderTarget->DrawLine(
            D2D1::Point2F(cx, cy - r * 0.98f), D2D1::Point2F(cx, cy - r * 0.02f), m_brush.Get(), 1.9f);
    } else if (iconKind == 4) {
        // Reiniciar: flecha circular (estilo "actualizar") con punta de flecha.
        const float ar = r * 0.80f;
        constexpr float kStartAngle = -2.4f;  // radianes
        constexpr float kSweep = 4.8f;        // ~275°, sentido horario
        const float endAngle = kStartAngle + kSweep;
        const D2D1_POINT_2F startPt = D2D1::Point2F(cx + ar * std::cos(kStartAngle), cy + ar * std::sin(kStartAngle));
        const D2D1_POINT_2F endPt = D2D1::Point2F(cx + ar * std::cos(endAngle), cy + ar * std::sin(endAngle));

        Microsoft::WRL::ComPtr<ID2D1PathGeometry> arcGeo;
        if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(arcGeo.GetAddressOf()))) {
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(arcGeo->Open(sink.GetAddressOf()))) {
                sink->BeginFigure(startPt, D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(
                    endPt, D2D1::SizeF(ar, ar), 0.0f,
                    D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                m_renderTarget->DrawGeometry(arcGeo.Get(), m_brush.Get(), 1.9f);
            }
        }

        // Punta de flecha, tangente al círculo en el extremo del arco.
        const float tangent = endAngle - 1.5708f;
        const D2D1_POINT_2F wing1 = D2D1::Point2F(
            endPt.x - r * 0.34f * std::cos(tangent) + r * 0.20f * std::cos(endAngle),
            endPt.y - r * 0.34f * std::sin(tangent) + r * 0.20f * std::sin(endAngle));
        const D2D1_POINT_2F wing2 = D2D1::Point2F(
            endPt.x + r * 0.34f * std::cos(tangent) + r * 0.20f * std::cos(endAngle),
            endPt.y + r * 0.34f * std::sin(tangent) + r * 0.20f * std::sin(endAngle));
        m_renderTarget->DrawLine(endPt, wing1, m_brush.Get(), 1.8f);
        m_renderTarget->DrawLine(endPt, wing2, m_brush.Get(), 1.8f);
    } else if (iconKind == 5) {
        // Cambiar de usuario: silueta de persona simple.
        m_renderTarget->FillEllipse(
            D2D1::Ellipse(D2D1::Point2F(cx, cy - r * 0.42f), r * 0.36f, r * 0.36f), m_brush.Get());
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> shoulders;
        if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(shoulders.GetAddressOf()))) {
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(shoulders->Open(sink.GetAddressOf()))) {
                sink->BeginFigure(D2D1::Point2F(cx - r * 0.82f, cy + r * 0.95f), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddBezier(D2D1::BezierSegment(
                    D2D1::Point2F(cx - r * 0.82f, cy + r * 0.18f),
                    D2D1::Point2F(cx - r * 0.46f, cy - r * 0.02f),
                    D2D1::Point2F(cx, cy - r * 0.02f)));
                sink->AddBezier(D2D1::BezierSegment(
                    D2D1::Point2F(cx + r * 0.46f, cy - r * 0.02f),
                    D2D1::Point2F(cx + r * 0.82f, cy + r * 0.18f),
                    D2D1::Point2F(cx + r * 0.82f, cy + r * 0.95f)));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                m_renderTarget->DrawGeometry(shoulders.Get(), m_brush.Get(), 1.8f);
            }
        }
    } else if (iconKind == 6) {
        // Protección de apagado: escudo (misma forma que el icono de "Limpiar AutoStart").
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> shield;
        if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(shield.GetAddressOf()))) {
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(shield->Open(sink.GetAddressOf()))) {
                sink->BeginFigure(D2D1::Point2F(cx, cy - r * 0.98f), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddLine(D2D1::Point2F(cx + r * 0.82f, cy - r * 0.62f));
                sink->AddLine(D2D1::Point2F(cx + r * 0.70f, cy + r * 0.32f));
                sink->AddLine(D2D1::Point2F(cx, cy + r * 0.98f));
                sink->AddLine(D2D1::Point2F(cx - r * 0.70f, cy + r * 0.32f));
                sink->AddLine(D2D1::Point2F(cx - r * 0.82f, cy - r * 0.62f));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                m_renderTarget->DrawGeometry(shield.Get(), m_brush.Get(), 1.8f);
            }
        }
    }
}

void MainWindow::DrawExtraActions(float alpha) {
    if (alpha <= 0.01f) return;

    auto drawCompactCard = [&](const D2D1_RECT_F& rect,
                               float hover,
                               float press,
                               bool focused,
                               D2D1_COLOR_F accent,
                               int iconKind,
                               const wchar_t* title,
                               const wchar_t* subtitle,
                               const wchar_t* hotkey) {
        D2D1_RECT_F r = rect;
        const float inset = press * 1.2f;
        r.left += inset;
        r.top += inset;
        r.right -= inset;
        r.bottom -= inset;

        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 11.0f, 11.0f);

        D2D1_COLOR_F fill = LerpColor(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.080f : 0.055f),
            D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.165f : 0.125f),
            hover);
        if (press > 0.01f) {
            fill = LerpColor(fill, WithAlpha(accent, 0.22f), press);
        }
        m_brush->SetColor(WithAlpha(fill, alpha));
        m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());

        if (hover > 0.01f) {
            m_brush->SetColor(WithAlpha(accent, 0.10f * hover * alpha));
            m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
        }

        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.22f + 0.18f * hover) * alpha));
        m_renderTarget->DrawLine(
            D2D1::Point2F(r.left + 10.0f, r.top + 1.0f),
            D2D1::Point2F(r.right - 10.0f, r.top + 1.0f),
            m_brush.Get(),
            1.1f);

        const float highlightAmt = std::max(hover, focused ? 0.70f : 0.0f);
        const D2D1_COLOR_F borderColor = LerpColor(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.22f : 0.14f),
            WithAlpha(accent, 0.90f),
            highlightAmt);
        m_brush->SetColor(WithAlpha(borderColor, alpha));
        m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), focused || hover > 0.2f ? 1.5f : 1.0f);

        const D2D1_RECT_F iconBox = D2D1::RectF(r.left + 12.0f, r.top + 10.0f, r.left + 46.0f, r.bottom - 10.0f);
        const D2D1_ROUNDED_RECT iconRR = D2D1::RoundedRect(iconBox, 8.0f, 8.0f);
        m_brush->SetColor(WithAlpha(accent, (0.15f + 0.12f * hover) * alpha));
        m_renderTarget->FillRoundedRectangle(iconRR, m_brush.Get());
        m_brush->SetColor(WithAlpha(accent, (0.34f + 0.38f * hover) * alpha));
        m_renderTarget->DrawRoundedRectangle(iconRR, m_brush.Get(), 1.0f);

        DrawExtraActionIcon(iconKind, iconBox, accent, alpha);

        const D2D1_RECT_F keyRect = D2D1::RectF(r.right - 30.0f, r.top + 8.0f, r.right - 12.0f, r.top + 26.0f);
        const D2D1_ROUNDED_RECT keyRR = D2D1::RoundedRect(keyRect, 5.0f, 5.0f);
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.06f + 0.06f * hover) * alpha));
        m_renderTarget->FillRoundedRectangle(keyRR, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(0.78f, 0.83f, 0.90f, 0.80f * alpha));
        m_renderTarget->DrawTextW(hotkey, 1, m_badgeFormat.Get(), keyRect, m_brush.Get());

        m_brush->SetColor(D2D1::ColorF(0.96f, 0.97f, 0.99f, alpha));
        m_renderTarget->DrawTextW(
            title,
            static_cast<UINT32>(wcslen(title)),
            m_cardTitleFormat.Get(),
            D2D1::RectF(iconBox.right + 10.0f, r.top + 7.0f, r.right - 34.0f, r.top + 28.0f),
            m_brush.Get());

        m_brush->SetColor(D2D1::ColorF(0.70f, 0.76f, 0.86f, alpha));
        m_renderTarget->DrawTextW(
            subtitle,
            static_cast<UINT32>(wcslen(subtitle)),
            m_cardSubFormat.Get(),
            D2D1::RectF(iconBox.right + 10.0f, r.top + 27.0f, r.right - 10.0f, r.bottom - 6.0f),
            m_brush.Get());
    };

    drawCompactCard(
        m_optimizeAllRect,
        m_optAllHoverAnim,
        m_optAllPressAnim,
        m_focusedItem == 4,
        D2D1::ColorF(0.16f, 0.84f, 0.52f, 1.0f),
        0,
        L"Optimizar Todo",
        L"Ejecuta los 5 módulos",
        L"5");

    drawCompactCard(
        m_paypalRect,
        m_paypalHoverAnim,
        m_paypalPressAnim,
        m_focusedItem == 5,
        D2D1::ColorF(0.08f, 0.54f, 0.96f, 1.0f),
        1,
        L"Donar por PayPal",
        L"Apoya con un monto",
        L"6");

    drawCompactCard(
        m_closeAppsRect,
        m_closeAppsHoverAnim,
        m_closeAppsPressAnim,
        false,
        D2D1::ColorF(0.92f, 0.36f, 0.36f, 1.0f),
        2,
        L"Cerrar programas abiertos",
        L"Cierra todo menos apps nativas de Windows",
        L"7");
}

void MainWindow::DrawPowerActions(float alpha) {
    if (alpha <= 0.01f) return;

    auto drawCard = [&](const D2D1_RECT_F& rect,
                         float hover,
                         float press,
                         D2D1_COLOR_F accent,
                         int iconKind,
                         const wchar_t* title,
                         const wchar_t* subtitle,
                         bool dimmed) {
        const float a = dimmed ? alpha * 0.45f : alpha;
        const float effHover = dimmed ? 0.0f : hover;
        const float effPress = dimmed ? 0.0f : press;

        D2D1_RECT_F r = rect;
        const float inset = effPress * 1.2f;
        r.left += inset;
        r.top += inset;
        r.right -= inset;
        r.bottom -= inset;

        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 11.0f, 11.0f);

        D2D1_COLOR_F fill = LerpColor(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.080f : 0.055f),
            D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.165f : 0.125f),
            effHover);
        if (effPress > 0.01f) {
            fill = LerpColor(fill, WithAlpha(accent, 0.22f), effPress);
        }
        m_brush->SetColor(WithAlpha(fill, a));
        m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());

        if (effHover > 0.01f) {
            m_brush->SetColor(WithAlpha(accent, 0.10f * effHover * a));
            m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
        }

        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.22f + 0.18f * effHover) * a));
        m_renderTarget->DrawLine(
            D2D1::Point2F(r.left + 10.0f, r.top + 1.0f),
            D2D1::Point2F(r.right - 10.0f, r.top + 1.0f),
            m_brush.Get(),
            1.1f);

        const D2D1_COLOR_F borderColor = LerpColor(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, m_backdropEnabled ? 0.22f : 0.14f),
            WithAlpha(accent, 0.90f),
            effHover);
        m_brush->SetColor(WithAlpha(borderColor, a));
        m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), effHover > 0.2f ? 1.5f : 1.0f);

        const D2D1_RECT_F iconBox = D2D1::RectF(r.left + 12.0f, r.top + 10.0f, r.left + 46.0f, r.bottom - 10.0f);
        const D2D1_ROUNDED_RECT iconRR = D2D1::RoundedRect(iconBox, 8.0f, 8.0f);
        m_brush->SetColor(WithAlpha(accent, (0.15f + 0.12f * effHover) * a));
        m_renderTarget->FillRoundedRectangle(iconRR, m_brush.Get());
        m_brush->SetColor(WithAlpha(accent, (0.34f + 0.38f * effHover) * a));
        m_renderTarget->DrawRoundedRectangle(iconRR, m_brush.Get(), 1.0f);

        DrawExtraActionIcon(iconKind, iconBox, accent, a);

        m_brush->SetColor(D2D1::ColorF(0.96f, 0.97f, 0.99f, a));
        m_renderTarget->DrawTextW(
            title,
            static_cast<UINT32>(wcslen(title)),
            m_cardTitleFormat.Get(),
            D2D1::RectF(iconBox.right + 10.0f, r.top + 7.0f, r.right - 10.0f, r.top + 28.0f),
            m_brush.Get());

        m_brush->SetColor(D2D1::ColorF(0.70f, 0.76f, 0.86f, a));
        m_renderTarget->DrawTextW(
            subtitle,
            static_cast<UINT32>(wcslen(subtitle)),
            m_cardSubFormat.Get(),
            D2D1::RectF(iconBox.right + 10.0f, r.top + 27.0f, r.right - 10.0f, r.bottom - 6.0f),
            m_brush.Get());
    };

    const bool guardOn = m_settings.shutdownProtectionEnabled;

    // Apagar y Reiniciar aparecen atenuados (pero siguen respondiendo al clic:
    // avisan por qué están bloqueados) mientras la protección esté activada.
    drawCard(
        m_shutdownRect, m_shutdownHoverAnim, m_shutdownPressAnim,
        D2D1::ColorF(0.95f, 0.35f, 0.35f, 1.0f), 3,
        L"Apagar",
        guardOn ? L"Bloqueado por la protección" : L"Apaga el equipo",
        guardOn);

    drawCard(
        m_restartRect, m_restartHoverAnim, m_restartPressAnim,
        D2D1::ColorF(0.96f, 0.62f, 0.14f, 1.0f), 4,
        L"Reiniciar",
        guardOn ? L"Bloqueado por la protección" : L"Reinicia el equipo",
        guardOn);

    drawCard(
        m_switchUserRect, m_switchUserHoverAnim, m_switchUserPressAnim,
        D2D1::ColorF(0.22f, 0.74f, 0.97f, 1.0f), 5,
        L"Cambiar de usuario",
        L"Bloquea y va a inicio de sesión",
        false);

    drawCard(
        m_shutdownProtectionRect, m_shutdownProtectionHoverAnim, m_shutdownProtectionPressAnim,
        guardOn ? D2D1::ColorF(0.18f, 0.82f, 0.62f, 1.0f) : D2D1::ColorF(0.55f, 0.60f, 0.70f, 1.0f), 6,
        L"Protección de apagado",
        guardOn ? L"Activada: no se puede apagar" : L"Desactivada",
        false);
}

void MainWindow::DrawProgressAndStatus(float width, float height, float alpha) {
    if (alpha <= 0.01f) return;

    std::wstring msg;
    bool isError = false;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        msg = m_statusMessage;
        isError = m_statusIsError;
    }

    const bool running = m_taskRunning.load();
    const float barTop = height - 138.0f;
    const float barH = 10.0f;
    const D2D1_RECT_F trackRect = D2D1::RectF(28.0f, barTop, width - 28.0f, barTop + barH);
    const D2D1_ROUNDED_RECT trackRR = D2D1::RoundedRect(trackRect, 5.0f, 5.0f);

    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f * alpha));
    m_renderTarget->FillRoundedRectangle(trackRR, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f * alpha));
    m_renderTarget->DrawRoundedRectangle(trackRR, m_brush.Get(), 0.8f);

    const float clampedProg = std::clamp(m_progressDisplay, 0.0f, 1.0f);
    if (clampedProg > 0.005f) {
        const float fillW = std::max(barH, (trackRect.right - trackRect.left) * clampedProg);
        const D2D1_RECT_F fillRect = D2D1::RectF(trackRect.left, trackRect.top, trackRect.left + fillW, trackRect.bottom);
        const D2D1_ROUNDED_RECT fillRR = D2D1::RoundedRect(fillRect, 5.0f, 5.0f);

        if (isError) {
            m_brush->SetColor(D2D1::ColorF(0.98f, 0.40f, 0.40f, 0.95f * alpha));
            m_renderTarget->FillRoundedRectangle(fillRR, m_brush.Get());
        } else {
            D2D1_GRADIENT_STOP gStops[2]{};
            gStops[0].position = 0.0f;
            gStops[0].color = D2D1::ColorF(0.16f, 0.86f, 0.56f, 0.98f * alpha);
            gStops[1].position = 1.0f;
            gStops[1].color = D2D1::ColorF(0.22f, 0.74f, 0.98f, 0.98f * alpha);

            Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> stopCol;
            Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> gradBrush;
            if (SUCCEEDED(m_renderTarget->CreateGradientStopCollection(gStops, 2, stopCol.GetAddressOf())) &&
                SUCCEEDED(m_renderTarget->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(fillRect.left, fillRect.top),
                        D2D1::Point2F(fillRect.right, fillRect.top)),
                    stopCol.Get(),
                    gradBrush.GetAddressOf()))) {
                m_renderTarget->FillRoundedRectangle(fillRR, gradBrush.Get());
            } else {
                m_brush->SetColor(D2D1::ColorF(0.22f, 0.84f, 0.65f, 0.95f * alpha));
                m_renderTarget->FillRoundedRectangle(fillRR, m_brush.Get());
            }

            if (running && fillW > 24.0f) {
                const float shimmerW = 46.0f;
                const float shimmerX = fillRect.left + (fillW + shimmerW) * m_shimmerPhase - shimmerW;
                const float sLeft = std::max(fillRect.left, shimmerX);
                const float sRight = std::min(fillRect.right, shimmerX + shimmerW);
                if (sRight > sLeft) {
                    const D2D1_RECT_F sRect = D2D1::RectF(sLeft, fillRect.top + 1.0f, sRight, fillRect.bottom - 1.0f);
                    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.38f * alpha));
                    m_renderTarget->FillRoundedRectangle(D2D1::RoundedRect(sRect, 4.0f, 4.0f), m_brush.Get());
                }
            }
        }
    }

    float textLeft = 28.0f;
    if (running) {
        const float pulse = 0.55f + 0.45f * std::sin(m_shimmerPhase * 6.28318f);
        const float dotX = 34.0f;
        const float dotY = barTop + 23.0f;
        m_brush->SetColor(D2D1::ColorF(0.24f, 0.86f, 0.72f, 0.35f * pulse * alpha));
        m_renderTarget->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 6.0f, 6.0f), m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(0.32f, 0.92f, 0.78f, 0.95f * alpha));
        m_renderTarget->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 3.0f, 3.0f), m_brush.Get());
        textLeft = 46.0f;
    }

    const D2D1_RECT_F statusRect = D2D1::RectF(textLeft, barTop + 11.0f, width - 84.0f, barTop + 35.0f);
    m_brush->SetColor(isError
        ? D2D1::ColorF(0.99f, 0.52f, 0.52f, alpha)
        : D2D1::ColorF(0.82f, 0.89f, 0.97f, 0.96f * alpha));
    m_renderTarget->DrawTextW(msg.c_str(), static_cast<UINT32>(msg.size()), m_statusFormat.Get(), statusRect, m_brush.Get());

    if (clampedProg > 0.005f || running) {
        const int pct = static_cast<int>(std::round(clampedProg * 100.0f));
        const std::wstring pctText = std::to_wstring(pct) + L"%";
        const D2D1_RECT_F pctRect = D2D1::RectF(width - 78.0f, barTop + 12.0f, width - 28.0f, barTop + 34.0f);
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f * alpha));
        m_renderTarget->FillRoundedRectangle(D2D1::RoundedRect(pctRect, 6.0f, 6.0f), m_brush.Get());
        m_brush->SetColor(isError
            ? D2D1::ColorF(0.99f, 0.55f, 0.55f, alpha)
            : D2D1::ColorF(0.45f, 0.92f, 0.78f, alpha));
        m_renderTarget->DrawTextW(pctText.c_str(), static_cast<UINT32>(pctText.size()), m_badgeFormat.Get(), pctRect, m_brush.Get());
    }
}

void MainWindow::DrawFooter(float, float, float alpha) {
    if (alpha <= 0.01f) return;

    const D2D1_ROUNDED_RECT cfgRR = D2D1::RoundedRect(m_settingsRect, 8.0f, 8.0f);
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.08f + 0.08f * m_settingsHoverAnim) * alpha));
    m_renderTarget->FillRoundedRectangle(cfgRR, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.18f + 0.18f * m_settingsHoverAnim) * alpha));
    m_renderTarget->DrawRoundedRectangle(cfgRR, m_brush.Get(), 1.0f);

    const wchar_t* cfgLabel = L"Configurar Auto-RAM";
    m_brush->SetColor(D2D1::ColorF(0.92f, 0.95f, 0.99f, alpha));
    m_renderTarget->DrawTextW(cfgLabel, static_cast<UINT32>(wcslen(cfgLabel)), m_buttonFormat.Get(), m_settingsRect, m_brush.Get());

    const D2D1_ROUNDED_RECT exitRR = D2D1::RoundedRect(m_exitRect, 8.0f, 8.0f);
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.08f + 0.08f * m_exitHoverAnim) * alpha));
    m_renderTarget->FillRoundedRectangle(exitRR, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.16f + 0.18f * m_exitHoverAnim) * alpha));
    m_renderTarget->DrawRoundedRectangle(exitRR, m_brush.Get(), 1.0f);

    const wchar_t* exitLabel = L"Salir";
    m_brush->SetColor(D2D1::ColorF(0.94f, 0.96f, 0.99f, alpha));
    m_renderTarget->DrawTextW(exitLabel, static_cast<UINT32>(wcslen(exitLabel)), m_buttonFormat.Get(), m_exitRect, m_brush.Get());
}

void MainWindow::DrawToggleSwitch(D2D1_RECT_F rect, bool on, float hover, float alpha) {
    const float radius = (rect.bottom - rect.top) * 0.5f;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);

    if (on) {
        m_brush->SetColor(D2D1::ColorF(0.18f, 0.82f, 0.62f, (0.85f + 0.15f * hover) * alpha));
        m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
    } else {
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.10f + 0.08f * hover) * alpha));
        m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.28f * alpha));
        m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), 1.0f);
    }

    const float knobR = radius - 3.5f;
    const float knobX = on ? (rect.right - radius) : (rect.left + radius);
    const float knobY = (rect.top + rect.bottom) * 0.5f;
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f * alpha));
    m_renderTarget->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, knobY), knobR, knobR), m_brush.Get());
}

void MainWindow::DrawStepperButton(D2D1_RECT_F rect, const wchar_t* label, float hover, bool enabled, float alpha) {
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, 7.0f, 7.0f);
    const float a = enabled ? alpha : alpha * 0.45f;
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.09f + 0.10f * hover) * a));
    m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (0.20f + 0.18f * hover) * a));
    m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), 1.0f);
    m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, a));
    m_renderTarget->DrawTextW(label, static_cast<UINT32>(wcslen(label)), m_buttonFormat.Get(), rect, m_brush.Get());
}

void MainWindow::DrawSettingsView(float width, float, float alpha) {
    if (alpha <= 0.01f) return;

    const float padX = 28.0f;
    const float rowH = 62.0f;
    const float rowGap = 12.0f;
    const float slide = (1.0f - alpha) * 14.0f;

    auto drawRowBg = [&](int idx, const wchar_t* title, const wchar_t* sub, float textRight) {
        const float top = 102.0f + idx * (rowH + rowGap) + slide;
        const D2D1_RECT_F r = D2D1::RectF(padX, top, width - padX, top + rowH);
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 12.0f, 12.0f);

        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (m_backdropEnabled ? 0.085f : 0.065f) * alpha));
        m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
        m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, (m_backdropEnabled ? 0.22f : 0.14f) * alpha));
        m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), 1.0f);

        m_brush->SetColor(D2D1::ColorF(0.96f, 0.97f, 0.99f, alpha));
        m_renderTarget->DrawTextW(
            title, static_cast<UINT32>(wcslen(title)), m_cardTitleFormat.Get(),
            D2D1::RectF(r.left + 16.0f, r.top + 10.0f, textRight, r.top + 32.0f), m_brush.Get());

        m_brush->SetColor(D2D1::ColorF(0.70f, 0.76f, 0.86f, alpha));
        m_renderTarget->DrawTextW(
            sub, static_cast<UINT32>(wcslen(sub)), m_cardSubFormat.Get(),
            D2D1::RectF(r.left + 16.0f, r.top + 33.0f, textRight, r.bottom - 8.0f), m_brush.Get());
    };

    // Row 0: Start with Windows
    drawRowBg(0, L"Iniciar con Windows", L"Arranca como administrador, minimizado en la bandeja", m_toggleStartupRect.left - 12.0f);
    DrawToggleSwitch(m_toggleStartupRect, m_settings.startWithWindows, m_hovered == HitTarget::ToggleStartWithWindows ? 1.0f : 0.0f, alpha);

    // Row 1: Minimize to Tray
    drawRowBg(1, L"Minimizar a la bandeja lateral", L"La X y minimizar lo dejan abierto en la bandeja", m_toggleTrayRect.left - 12.0f);
    DrawToggleSwitch(m_toggleTrayRect, m_settings.minimizeToTray, m_hovered == HitTarget::ToggleMinimizeToTray ? 1.0f : 0.0f, alpha);

    // Row 2: Auto clean when RAM exceeds %
    drawRowBg(2, L"Limpiar RAM al superar límite", L"Evita que el consumo de memoria pase este valor", m_threshMinusRect.left - 10.0f);
    DrawStepperButton(m_threshMinusRect, L"-", m_hovered == HitTarget::ThresholdMinus ? 1.0f : 0.0f, m_settings.autoCleanOnThreshold, alpha);
    const std::wstring threshText = std::to_wstring(m_settings.ramThresholdPercent) + L"%";
    m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, m_settings.autoCleanOnThreshold ? alpha : alpha * 0.45f));
    m_renderTarget->DrawTextW(
        threshText.c_str(), static_cast<UINT32>(threshText.size()), m_buttonFormat.Get(),
        D2D1::RectF(m_threshMinusRect.right, m_threshMinusRect.top, m_threshPlusRect.left, m_threshPlusRect.bottom),
        m_brush.Get());
    DrawStepperButton(m_threshPlusRect, L"+", m_hovered == HitTarget::ThresholdPlus ? 1.0f : 0.0f, m_settings.autoCleanOnThreshold, alpha);
    DrawToggleSwitch(m_toggleThreshRect, m_settings.autoCleanOnThreshold, m_hovered == HitTarget::ToggleThreshold ? 1.0f : 0.0f, alpha);

    // Row 3: Auto clean every X minutes
    drawRowBg(3, L"Limpieza automática periódica", L"Libera RAM y caché cada cierto tiempo", m_intervalMinusRect.left - 10.0f);
    DrawStepperButton(m_intervalMinusRect, L"-", m_hovered == HitTarget::IntervalMinus ? 1.0f : 0.0f, m_settings.autoCleanIntervalEnabled, alpha);
    const std::wstring intText = std::to_wstring(m_settings.intervalMinutes) + L" min";
    m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, m_settings.autoCleanIntervalEnabled ? alpha : alpha * 0.45f));
    m_renderTarget->DrawTextW(
        intText.c_str(), static_cast<UINT32>(intText.size()), m_buttonFormat.Get(),
        D2D1::RectF(m_intervalMinusRect.right, m_intervalMinusRect.top, m_intervalPlusRect.left, m_intervalPlusRect.bottom),
        m_brush.Get());
    DrawStepperButton(m_intervalPlusRect, L"+", m_hovered == HitTarget::IntervalPlus ? 1.0f : 0.0f, m_settings.autoCleanIntervalEnabled, alpha);
    DrawToggleSwitch(m_toggleIntervalRect, m_settings.autoCleanIntervalEnabled, m_hovered == HitTarget::ToggleInterval ? 1.0f : 0.0f, alpha);

    // Row 4: Liberar espacio en disco
    drawRowBg(4, L"Liberar espacio en disco", L"Papelera, temporales y Windows.old", m_diskDriveMinusRect.left - 10.0f);
    const bool diskBusy = m_taskRunning.load();
    DrawStepperButton(m_diskDriveMinusRect, L"-", m_hovered == HitTarget::DiskDriveMinus ? 1.0f : 0.0f, !diskBusy, alpha);
    std::wstring driveText = L"?:";
    if (!m_availableDrives.empty()) {
        driveText = std::wstring(1, m_availableDrives[m_selectedDriveIndex]) + L":";
    }
    m_brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, diskBusy ? alpha * 0.45f : alpha));
    m_renderTarget->DrawTextW(
        driveText.c_str(), static_cast<UINT32>(driveText.size()), m_buttonFormat.Get(),
        D2D1::RectF(m_diskDriveMinusRect.right, m_diskDriveMinusRect.top, m_diskDrivePlusRect.left, m_diskDrivePlusRect.bottom),
        m_brush.Get());
    DrawStepperButton(m_diskDrivePlusRect, L"+", m_hovered == HitTarget::DiskDrivePlus ? 1.0f : 0.0f, !diskBusy, alpha);
    DrawStepperButton(m_diskCleanupRect, L"Limpiar", m_hovered == HitTarget::DiskCleanupButton ? 1.0f : 0.0f, !diskBusy, alpha);

    // Row 5: Mostrar FPS en pantalla
    {
        const std::wstring fpsSub = m_settings.showFpsOverlay
            ? fps::GetDiagnosticsText()
            : L"Contador verde arriba a la izquierda";
        drawRowBg(5, L"Mostrar FPS en pantalla", fpsSub.c_str(), m_toggleFpsRect.left - 12.0f);
    }
    DrawToggleSwitch(m_toggleFpsRect, m_settings.showFpsOverlay, m_hovered == HitTarget::ToggleShowFps ? 1.0f : 0.0f, alpha);

    // Back / Save button
    const D2D1_ROUNDED_RECT backRR = D2D1::RoundedRect(m_settingsBackRect, 9.0f, 9.0f);
    m_brush->SetColor(D2D1::ColorF(0.18f, 0.82f, 0.62f, (0.82f + 0.18f * m_settingsBackHoverAnim) * alpha));
    m_renderTarget->FillRoundedRectangle(backRR, m_brush.Get());
    const wchar_t* backLabel = L"Guardar y Volver";
    m_brush->SetColor(D2D1::ColorF(0.05f, 0.07f, 0.10f, alpha));
    m_renderTarget->DrawTextW(backLabel, static_cast<UINT32>(wcslen(backLabel)), m_buttonFormat.Get(), m_settingsBackRect, m_brush.Get());
}

void MainWindow::DrawCredits(float width, float height) {
    const float dividerY = height - 40.0f;
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f));
    m_renderTarget->DrawLine(D2D1::Point2F(28.0f, dividerY), D2D1::Point2F(width - 28.0f, dividerY), m_brush.Get(), 1.0f);

    const float pillW = 296.0f;
    const float pillH = 22.0f;
    const D2D1_RECT_F pillRect = D2D1::RectF(
        (width - pillW) * 0.5f,
        height - 31.0f,
        (width + pillW) * 0.5f,
        height - 31.0f + pillH);
    const D2D1_ROUNDED_RECT pillRR = D2D1::RoundedRect(pillRect, 11.0f, 11.0f);

    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f));
    m_renderTarget->FillRoundedRectangle(pillRR, m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
    m_renderTarget->DrawRoundedRectangle(pillRR, m_brush.Get(), 0.8f);

    const float dotX = pillRect.left + 14.0f;
    const float dotY = (pillRect.top + pillRect.bottom) * 0.5f;
    m_brush->SetColor(D2D1::ColorF(0.35f, 0.72f, 1.0f, 0.30f));
    m_renderTarget->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 5.0f, 5.0f), m_brush.Get());
    m_brush->SetColor(D2D1::ColorF(0.45f, 0.80f, 1.0f, 0.95f));
    m_renderTarget->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dotX, dotY), 2.5f, 2.5f), m_brush.Get());

    const std::wstring credits = L"Programa creado por Pedro Gonzalez  •  2026";
    m_brush->SetColor(D2D1::ColorF(0.80f, 0.86f, 0.94f, 0.92f));
    D2D1_RECT_F textRect = pillRect;
    textRect.left += 12.0f;
    m_renderTarget->DrawTextW(credits.c_str(), static_cast<UINT32>(credits.size()), m_creditsFormat.Get(), textRect, m_brush.Get());
}

void MainWindow::DrawToast(float width) {
    if (m_toastAlpha <= 0.01f || m_toastMessage.empty()) return;

    const float toastW = width - 56.0f;
    const float toastH = 58.0f;
    const float toastLeft = (width - toastW) * 0.5f;
    const float toastTop = 104.0f;
    const D2D1_RECT_F rect = D2D1::RectF(toastLeft, toastTop, toastLeft + toastW, toastTop + toastH);
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, 12.0f, 12.0f);

    const D2D1_COLOR_F accent = m_toastIsWarning
        ? D2D1::ColorF(0.95f, 0.35f, 0.35f, 1.0f)
        : D2D1::ColorF(0.18f, 0.82f, 0.62f, 1.0f);

    m_brush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.13f, 0.92f * m_toastAlpha));
    m_renderTarget->FillRoundedRectangle(rr, m_brush.Get());
    m_brush->SetColor(WithAlpha(accent, 0.85f * m_toastAlpha));
    m_renderTarget->DrawRoundedRectangle(rr, m_brush.Get(), 1.4f);

    const D2D1_RECT_F stripe = D2D1::RectF(rect.left, rect.top + 6.0f, rect.left + 4.0f, rect.bottom - 6.0f);
    m_brush->SetColor(WithAlpha(accent, m_toastAlpha));
    m_renderTarget->FillRoundedRectangle(D2D1::RoundedRect(stripe, 2.0f, 2.0f), m_brush.Get());

    // Icono: triángulo de aviso con "!" dentro.
    const D2D1_RECT_F iconBox = D2D1::RectF(rect.left + 16.0f, rect.top + 9.0f, rect.left + 48.0f, rect.bottom - 9.0f);
    const float cx = (iconBox.left + iconBox.right) * 0.5f;
    const float cy = (iconBox.top + iconBox.bottom) * 0.5f;
    const float tr = std::min(iconBox.right - iconBox.left, iconBox.bottom - iconBox.top) * 0.42f;
    m_brush->SetColor(WithAlpha(accent, m_toastAlpha));
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> tri;
    if (SUCCEEDED(m_d2dFactory->CreatePathGeometry(tri.GetAddressOf()))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(tri->Open(sink.GetAddressOf()))) {
            sink->BeginFigure(D2D1::Point2F(cx, cy - tr), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddLine(D2D1::Point2F(cx + tr * 0.95f, cy + tr * 0.80f));
            sink->AddLine(D2D1::Point2F(cx - tr * 0.95f, cy + tr * 0.80f));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            m_renderTarget->DrawGeometry(tri.Get(), m_brush.Get(), 1.8f);
        }
    }
    m_renderTarget->FillRectangle(D2D1::RectF(cx - 1.4f, cy - tr * 0.30f, cx + 1.4f, cy + tr * 0.15f), m_brush.Get());
    m_renderTarget->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + tr * 0.48f), 1.6f, 1.6f), m_brush.Get());

    m_brush->SetColor(D2D1::ColorF(0.96f, 0.97f, 0.99f, m_toastAlpha));
    m_renderTarget->DrawTextW(
        m_toastMessage.c_str(),
        static_cast<UINT32>(m_toastMessage.size()),
        m_cardSubFormat.Get(),
        D2D1::RectF(iconBox.right + 10.0f, rect.top + 6.0f, rect.right - 14.0f, rect.bottom - 6.0f),
        m_brush.Get());
}

void MainWindow::Render() {
    if (!CreateDeviceResources()) return;

    m_renderTarget->BeginDraw();

    DrawBackgroundAndBorder(kLogicalWidth, kLogicalHeight);
    DrawHeader(kLogicalWidth);

    const float mainAlpha = 1.0f - m_settingsAnim;
    DrawMainGrid(mainAlpha);
    DrawExtraActions(mainAlpha);
    DrawPowerActions(mainAlpha);
    DrawProgressAndStatus(kLogicalWidth, kLogicalHeight, mainAlpha);
    DrawFooter(kLogicalWidth, kLogicalHeight, mainAlpha);
    DrawSettingsView(kLogicalWidth, kLogicalHeight, m_settingsAnim);
    DrawCredits(kLogicalWidth, kLogicalHeight);
    DrawToast(kLogicalWidth);

    const HRESULT hr = m_renderTarget->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
    }
}

LRESULT CALLBACK MainWindow::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

namespace {
constexpr wchar_t kFpsOverlayClassName[] = L"SystemOfPerformance_FpsOverlay";

// Color clave transparente: magenta puro. No se usa negro porque el contorno
// del texto (ver abajo) se dibuja en negro, y si la clave fuera negra ese
// contorno desaparecería junto con el fondo.
constexpr COLORREF kOverlayColorKey = RGB(255, 0, 255);

struct FpsOverlayData {
    wchar_t text[32];
    LONG fontPx;
    LONG padPx;
};

HFONT CreateOverlayFont(LONG fontPx) {
    return CreateFontW(
        -fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

LRESULT CALLBACK FpsOverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);

            HBRUSH keyBrush = CreateSolidBrush(kOverlayColorKey);
            FillRect(hdc, &rc, keyBrush);
            DeleteObject(keyBrush);

            const FpsOverlayData* data = reinterpret_cast<const FpsOverlayData*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (data && data->text[0]) {
                HFONT font = CreateOverlayFont(data->fontPx > 0 ? data->fontPx : 32);
                HGDIOBJ oldFont = font ? SelectObject(hdc, font) : nullptr;
                SetBkMode(hdc, TRANSPARENT);

                RECT textRc = rc;
                InflateRect(&textRc, -data->padPx, -data->padPx);

                // Contorno negro alrededor del número para que se lea sobre cualquier
                // color de fondo del juego, igual que hace el contador de FRAPS.
                static const POINT kOutlineOffsets[] = {
                    {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}
                };
                SetTextColor(hdc, RGB(0, 0, 0));
                for (const POINT& o : kOutlineOffsets) {
                    RECT outlineRc = textRc;
                    OffsetRect(&outlineRc, o.x, o.y);
                    DrawTextW(hdc, data->text, -1, &outlineRc, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
                }

                SetTextColor(hdc, RGB(60, 230, 110)); // verde bien visible
                DrawTextW(hdc, data->text, -1, &textRc, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);

                if (oldFont) SelectObject(hdc, oldFont);
                if (font) DeleteObject(font);
            }

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCHITTEST:
            return HTTRANSPARENT; // nunca intercepta clics (clic-a-través)
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}
} // namespace

void MainWindow::CreateFpsOverlayWindowIfNeeded() {
    if (m_fpsOverlayHwnd) return;

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = FpsOverlayWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kFpsOverlayClassName;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        classRegistered = true;
    }

    // Tamaño inicial mínimo: UpdateFpsOverlay lo ajusta de inmediato al texto real
    // antes de mostrarlo, como el recuadro ceñido al número que usa FRAPS.
    m_fpsOverlayHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kFpsOverlayClassName, L"", WS_POPUP,
        16, 16, 10, 10, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);

    if (m_fpsOverlayHwnd) {
        SetLayeredWindowAttributes(m_fpsOverlayHwnd, kOverlayColorKey, 0, LWA_COLORKEY);
    }
}

void MainWindow::DestroyFpsOverlayWindow() {
    if (m_fpsOverlayHwnd) {
        DestroyWindow(m_fpsOverlayHwnd);
        m_fpsOverlayHwnd = nullptr;
    }
}

void MainWindow::UpdateFpsOverlay() {
    if (!m_settings.showFpsOverlay) return;
    CreateFpsOverlayWindowIfNeeded();
    if (!m_fpsOverlayHwnd) return;

    const int value = fps::GetForegroundFps();

    // Siempre visible mientras la opción esté activa (no se oculta ni parpadea);
    // si de momento no hay datos de ningún proceso, muestra un marcador fijo.
    static FpsOverlayData s_data{};
    if (value >= 0) {
        swprintf_s(s_data.text, L"%d FPS", value);
    } else {
        swprintf_s(s_data.text, L"-- FPS");
    }
    s_data.fontPx = MulDiv(34, static_cast<int>(m_dpi), 96);
    s_data.padPx = MulDiv(6, static_cast<int>(m_dpi), 96);

    // Mide el texto con la fuente actual para que la ventana quede ceñida al
    // número exacto (sin recuadro visible alrededor), al estilo FRAPS.
    HDC screenDc = GetDC(nullptr);
    HFONT measureFont = CreateOverlayFont(s_data.fontPx);
    HGDIOBJ oldFont = measureFont ? SelectObject(screenDc, measureFont) : nullptr;
    RECT measureRc{};
    DrawTextW(screenDc, s_data.text, -1, &measureRc, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_CALCRECT);
    if (oldFont) SelectObject(screenDc, oldFont);
    if (measureFont) DeleteObject(measureFont);
    ReleaseDC(nullptr, screenDc);

    const int textW = measureRc.right - measureRc.left;
    const int textH = measureRc.bottom - measureRc.top;
    const int w = textW + static_cast<int>(s_data.padPx) * 2 + 2; // +2 por el contorno de 1px
    const int h = textH + static_cast<int>(s_data.padPx) * 2 + 2;

    SetWindowLongPtrW(m_fpsOverlayHwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&s_data));

    // Se posiciona en la esquina superior izquierda del monitor donde está la
    // ventana en primer plano (para que siga al juego si usas varias pantallas).
    const HWND fg = GetForegroundWindow();
    HMONITOR monitor = MonitorFromWindow(fg ? fg : m_hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    int x = 16;
    int y = 70;
    if (GetMonitorInfoW(monitor, &mi)) {
        x = mi.rcMonitor.left + MulDiv(16, static_cast<int>(m_dpi), 96);
        y = mi.rcMonitor.top + MulDiv(70, static_cast<int>(m_dpi), 96); // un poco más abajo del borde superior
    }

    SetWindowPos(m_fpsOverlayHwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(m_fpsOverlayHwnd, nullptr, FALSE);
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    static const UINT showMsg = RegisterWindowMessageW(kShowWindowMessageName);
    if (msg == showMsg) {
        RestoreFromTray();
        return 0;
    }
    // El Explorador se reinició (o aún no existía al iniciar sesión): reinsertar el icono.
    if (m_taskbarCreatedMsg != 0 && msg == m_taskbarCreatedMsg) {
        m_trayAdded = false;
        AddTrayIcon();
        return 0;
    }

    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(m_hwnd, &ps);
            Render();
            EndPaint(m_hwnd, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED && m_settings.minimizeToTray) {
                ShowWindow(m_hwnd, SW_HIDE);
                return 0;
            }
            if (m_renderTarget) {
                const UINT w = LOWORD(lParam);
                const UINT h = HIWORD(lParam);
                m_renderTarget->Resize(D2D1::SizeU(std::max(1u, w), std::max(1u, h)));
            }
            return 0;

        case WM_DPICHANGED: {
            m_dpi = HIWORD(wParam);
            if (m_renderTarget) {
                m_renderTarget->SetDpi(static_cast<float>(m_dpi), static_cast<float>(m_dpi));
            }
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(
                m_hwnd, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_MOUSEMOVE:
            OnMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;

        case WM_MOUSELEAVE:
            OnMouseLeave();
            return 0;

        case WM_LBUTTONDOWN:
            OnLButtonDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;

        case WM_LBUTTONUP:
            OnLButtonUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                const bool interactive = (m_hovered != HitTarget::None && m_hovered != HitTarget::DragArea);
                SetCursor(LoadCursorW(nullptr, interactive ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_KEYDOWN:
            OnKeyDown(wParam);
            return 0;

        case WM_TIMER:
            if (wParam == kAnimTimerId) {
                OnAnimTimer();
                return 0;
            }
            if (wParam == kStatsTimerId) {
                OnStatsTimer();
                return 0;
            }
            if (wParam == kFpsTimerId) {
                UpdateFpsOverlay();
                return 0;
            }
            break;

        case WM_APP_PROGRESS:
            StartAnimationTimer();
            if (IsWindowVisible(m_hwnd)) {
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_APP_DONE:
            m_memStats = GetMemoryStats();
            UpdateTrayTooltip();
            StartAnimationTimer();
            if (IsWindowVisible(m_hwnd)) {
                InvalidateRect(m_hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_APP_TRAY:
            if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                RestoreFromTray();
            } else if (lParam == WM_RBUTTONUP) {
                ShowTrayContextMenu();
            }
            return 0;

        case WM_SETTINGCHANGE:
        case WM_DWMCOMPOSITIONCHANGED:
            ConfigureWindowAppearance();
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return 0;

        // Windows pregunta a todas las apps antes de apagar/reiniciar/cerrar sesión
        // (salvo que el llamador use EWX_FORCE). Si la protección está activa, la
        // rechazamos aquí para que el apagado no continúe.
        case WM_QUERYENDSESSION:
            if (m_settings.shutdownProtectionEnabled) {
                if (!m_shutdownBlockReasonSet) {
                    m_shutdownBlockReasonSet = ShutdownBlockReasonCreate(
                        m_hwnd, L"Protección de apagado activada en System Of Performance.") != FALSE;
                }
                return FALSE;
            }
            return TRUE;

        case WM_CLOSE:
            DestroyWindow(m_hwnd);
            return 0;

        case WM_DESTROY:
            if (m_shutdownBlockReasonSet) {
                ShutdownBlockReasonDestroy(m_hwnd);
                m_shutdownBlockReasonSet = false;
            }
            RemoveTrayIcon();
            KillTimer(m_hwnd, kStatsTimerId);
            KillTimer(m_hwnd, kFpsTimerId);
            DestroyFpsOverlayWindow();
            fps::Stop();
            if (m_animating) {
                KillTimer(m_hwnd, kAnimTimerId);
                m_animating = false;
            }
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(m_hwnd, msg, wParam, lParam);
}
