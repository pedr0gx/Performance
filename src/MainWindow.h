#pragma once

#include "SystemOptimizer.h"

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <array>
#include <vector>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

class MainWindow {
public:
    explicit MainWindow(bool dryRun = false);
    ~MainWindow();

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool Create();
    void Show(bool startMinimized = false);
    int RunMessageLoop();

private:
    struct ActionCard {
        OptimizeTask task;
        const wchar_t* title;
        const wchar_t* subtitle;
        const wchar_t* hotkeyLabel;
        D2D1_COLOR_F accentColor;
        D2D1_RECT_F rect{};
        float hoverAnim = 0.0f;
        float pressAnim = 0.0f;
    };

    enum class HitTarget {
        None,
        MinimizeButton,
        CloseButton,
        Card0,
        Card1,
        Card2,
        Card3,
        OptimizeAllButton,
        PaypalButton,
        CloseAppsButton,
        ShutdownButton,
        RestartButton,
        SwitchUserButton,
        ToggleShutdownProtection,
        SettingsButton,
        ExitButton,
        // Settings view controls
        ToggleStartWithWindows,
        ToggleMinimizeToTray,
        ToggleThreshold,
        ThresholdMinus,
        ThresholdPlus,
        ToggleInterval,
        IntervalMinus,
        IntervalPlus,
        DiskDriveMinus,
        DiskDrivePlus,
        DiskCleanupButton,
        ToggleShowFps,
        SettingsBackButton,
        DragArea
    };

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateDeviceIndependentResources();
    bool CreateDeviceResources();
    void DiscardDeviceResources();
    void ConfigureWindowAppearance();
    void CenterWindowOnActiveMonitor();

    void AddTrayIcon();
    void RemoveTrayIcon();
    void UpdateTrayTooltip();
    HICON CreatePercentIcon(uint32_t percent) const;
    void ShowTrayContextMenu();
    void MinimizeOrHideToTray();
    void RestoreFromTray();

    void UpdateLayout();
    void Render();
    void DrawBackgroundAndBorder(float width, float height);
    void DrawHeader(float width);
    void DrawHeaderButtons();
    void DrawMainGrid(float alpha);
    void DrawActionCard(const ActionCard& card, int index, float alpha);
    void DrawCardIcon(OptimizeTask task, D2D1_RECT_F bounds, D2D1_COLOR_F color, float alpha);
    void DrawExtraActions(float alpha);
    void DrawExtraActionIcon(int iconKind, D2D1_RECT_F bounds, D2D1_COLOR_F color, float alpha);
    void DrawPowerActions(float alpha);
    void DrawProgressAndStatus(float width, float height, float alpha);
    void DrawFooter(float width, float height, float alpha);
    void DrawSettingsView(float width, float height, float alpha);
    void DrawToggleSwitch(D2D1_RECT_F rect, bool on, float hover, float alpha);
    void DrawStepperButton(D2D1_RECT_F rect, const wchar_t* label, float hover, bool enabled, float alpha);
    void DrawCredits(float width, float height);
    void DrawToast(float width);

    HitTarget HitTestDip(float xDip, float yDip) const;
    D2D1_POINT_2F ClientToDip(int xPx, int yPx) const;

    void OnMouseMove(int xPx, int yPx);
    void OnMouseLeave();
    void OnLButtonDown(int xPx, int yPx);
    void OnLButtonUp(int xPx, int yPx);
    void OnKeyDown(WPARAM vk);
    void OnAnimTimer();
    void OnStatsTimer();
    void StartAnimationTimer();

    void StartTask(OptimizeTask task);
    void TriggerPaypalDonate();
    void TriggerShutdown();
    void TriggerRestart();
    void TriggerSwitchUser();
    void SetShutdownProtection(bool enabled);
    void ShowToast(const std::wstring& message, bool isWarning);
    void PersistSettings();

    HWND m_hwnd = nullptr;
    UINT m_dpi = 96;
    bool m_dryRun = false;
    bool m_backdropEnabled = false;
    bool m_trackingMouse = false;
    bool m_animating = false;
    bool m_trayAdded = false;
    HICON m_trayIcon = nullptr;                 // icono dinámico con el % de RAM
    uint32_t m_trayIconPercent = UINT32_MAX;    // % que muestra el icono actual
    UINT m_taskbarCreatedMsg = 0;               // reinsertar icono si el Explorador se reinicia
    NOTIFYICONDATAW m_nid{};

    SystemSessionInfo m_sessionInfo;
    MemoryStats m_memStats;
    AutoOptimizeSettings m_settings;

    Microsoft::WRL::ComPtr<ID2D1Factory> m_d2dFactory;
    Microsoft::WRL::ComPtr<IDWriteFactory> m_dwriteFactory;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> m_renderTarget;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> m_brush;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> m_glassSheenBrush;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> m_appIconBitmap;
    HICON m_iconLarge = nullptr;
    HICON m_iconSmall = nullptr;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_titleFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_subtitleFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_cardTitleFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_cardSubFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_badgeFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_buttonFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_statusFormat;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_creditsFormat;

    std::array<ActionCard, 4> m_cards;

    D2D1_RECT_F m_minimizeRect{};
    D2D1_RECT_F m_closeRect{};
    D2D1_RECT_F m_optimizeAllRect{};
    D2D1_RECT_F m_paypalRect{};
    D2D1_RECT_F m_closeAppsRect{};
    D2D1_RECT_F m_shutdownRect{};
    D2D1_RECT_F m_restartRect{};
    D2D1_RECT_F m_switchUserRect{};
    D2D1_RECT_F m_shutdownProtectionRect{};
    D2D1_RECT_F m_settingsRect{};
    D2D1_RECT_F m_exitRect{};

    // Settings view rects
    D2D1_RECT_F m_toggleStartupRect{};
    D2D1_RECT_F m_toggleTrayRect{};
    D2D1_RECT_F m_toggleThreshRect{};
    D2D1_RECT_F m_threshMinusRect{};
    D2D1_RECT_F m_threshPlusRect{};
    D2D1_RECT_F m_toggleIntervalRect{};
    D2D1_RECT_F m_intervalMinusRect{};
    D2D1_RECT_F m_intervalPlusRect{};
    D2D1_RECT_F m_diskDriveMinusRect{};
    D2D1_RECT_F m_diskDrivePlusRect{};
    D2D1_RECT_F m_diskCleanupRect{};
    D2D1_RECT_F m_toggleFpsRect{};
    D2D1_RECT_F m_settingsBackRect{};

    HitTarget m_hovered = HitTarget::None;
    HitTarget m_pressed = HitTarget::None;
    int m_focusedItem = 0; // 0..5

    bool m_settingsOpen = false;
    float m_settingsAnim = 0.0f;

    float m_minHoverAnim = 0.0f;
    float m_closeHoverAnim = 0.0f;
    float m_optAllHoverAnim = 0.0f;
    float m_optAllPressAnim = 0.0f;
    float m_paypalHoverAnim = 0.0f;
    float m_paypalPressAnim = 0.0f;
    float m_closeAppsHoverAnim = 0.0f;
    float m_closeAppsPressAnim = 0.0f;
    float m_shutdownHoverAnim = 0.0f;
    float m_shutdownPressAnim = 0.0f;
    float m_restartHoverAnim = 0.0f;
    float m_restartPressAnim = 0.0f;
    float m_switchUserHoverAnim = 0.0f;
    float m_switchUserPressAnim = 0.0f;
    float m_shutdownProtectionHoverAnim = 0.0f;
    float m_shutdownProtectionPressAnim = 0.0f;
    float m_settingsHoverAnim = 0.0f;
    float m_exitHoverAnim = 0.0f;
    float m_settingsBackHoverAnim = 0.0f;

    std::atomic<bool> m_taskRunning{false};
    OptimizeTask m_activeTask = OptimizeTask::OptimizeAll;
    std::thread m_workerThread;
    std::mutex m_stateMutex;
    float m_taskProgress = 0.0f;
    float m_progressDisplay = 0.0f;
    float m_shimmerPhase = 0.0f;
    std::wstring m_statusMessage = L"Listo para optimizar tu equipo.";
    bool m_statusIsError = false;

    // Aviso moderno (toast) flotante, usado p. ej. cuando la protección de
    // apagado bloquea el botón Apagar/Reiniciar.
    std::wstring m_toastMessage;
    bool m_toastIsWarning = false;
    float m_toastAlpha = 0.0f;
    float m_toastTargetAlpha = 0.0f;
    uint64_t m_toastHideAtMs = 0;

    // Protección de apagado: mientras esté activa, Windows avisa a esta app
    // antes de apagar/reiniciar (WM_QUERYENDSESSION) y esta la rechaza.
    bool m_shutdownBlockReasonSet = false;

    uint64_t m_lastThresholdCleanTick = 0;
    uint64_t m_lastIntervalCleanTick = 0;

    std::vector<wchar_t> m_availableDrives; // unidades fijas detectadas (al menos una)
    int m_selectedDriveIndex = 0;

    // Overlay de FPS: ventanita aparte, siempre encima, verde, arriba a la izquierda.
    HWND m_fpsOverlayHwnd = nullptr;
    void CreateFpsOverlayWindowIfNeeded();
    void DestroyFpsOverlayWindow();
    void UpdateFpsOverlay(); // posiciona, muestra/oculta y repinta según el dato actual
};
