#include "MainWindow.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <string>
#include <string_view>

namespace {

constexpr wchar_t kWindowClassName[] = L"SystemOfPerformanceGlassWindowClass";
constexpr wchar_t kShowWindowMessageName[] = L"SystemOfPerformance_ShowWindow";
constexpr wchar_t kSingleInstanceMutex[] = L"Local\\SystemOfPerformance_SingleInstance";

bool HasFlag(int argc, LPWSTR* argv, std::wstring_view flag) {
    for (int i = 1; i < argc; ++i) {
        if (std::wstring_view(argv[i]) == flag) {
            return true;
        }
    }
    return false;
}

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

// Red de seguridad: el manifiesto ya exige administrador, pero si el exe se
// compiló sin él, se relanza elevado automáticamente (sin botón manual).
bool RelaunchElevated() {
    wchar_t exePath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    if (len == 0 || len >= std::size(exePath)) {
        return false;
    }

    // Reenvía los argumentos originales (--minimized, --dry-run...), entre comillas.
    std::wstring params;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv != nullptr) {
        for (int i = 1; i < argc; ++i) {
            if (!params.empty()) params += L' ';
            params += L'"';
            params += argv[i];
            params += L'"';
        }
        LocalFree(argv);
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exePath;
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (!IsProcessElevated()) {
        if (RelaunchElevated()) {
            return 0;
        }
        MessageBoxW(nullptr,
            L"System Of Performance necesita ejecutarse como administrador.",
            L"System Of Performance", MB_ICONERROR | MB_OK);
        return 1;
    }

    // Instancia única: si ya está abierto (p. ej. en la bandeja), se muestra ese y se sale.
    HANDLE instanceMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    if (instanceMutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kWindowClassName, nullptr);
        if (existing != nullptr) {
            PostMessageW(existing, RegisterWindowMessageW(kShowWindowMessageName), 0, 0);
        }
        CloseHandle(instanceMutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool dryRun = argv != nullptr && (HasFlag(argc, argv, L"--dry-run") || HasFlag(argc, argv, L"--test"));
    const bool startMinimized = argv != nullptr && HasFlag(argc, argv, L"--minimized");
    if (argv != nullptr) {
        LocalFree(argv);
    }

    int exitCode = 0;
    {
        MainWindow window(dryRun);
        if (!window.Create()) {
            MessageBoxW(nullptr, L"No se pudo inicializar System Of Performance.", L"System Of Performance", MB_ICONERROR | MB_OK);
            CoUninitialize();
            if (instanceMutex != nullptr) {
                CloseHandle(instanceMutex);
            }
            return 1;
        }

        window.Show(startMinimized);
        exitCode = window.RunMessageLoop();
    }

    CoUninitialize();
    if (instanceMutex != nullptr) {
        CloseHandle(instanceMutex);
    }
    return exitCode;
}
