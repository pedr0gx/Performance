#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

enum class OptimizeTask {
    FreeRam = 0,
    CleanTempFiles = 1,
    CleanAutoStart = 2,
    CleanEventLogs = 3,
    OptimizeExplorer = 4,
    OptimizeAll = 5,
    CloseApps = 6,     // Botón aparte: NO forma parte de "Optimizar Todo" (cierra programas)
    DiskCleanup = 7    // Botón aparte: limpia la unidad elegida (Papelera, temporales, Windows.old)
};

struct MemoryStats {
    uint64_t totalBytes = 0;
    uint64_t availBytes = 0;
    uint32_t usedPercent = 0;
};

struct SystemSessionInfo {
    std::wstring displayName;
    std::wstring computerName;
    bool isAdmin = false;
};

struct OptimizeResult {
    bool success = false;
    std::wstring summary;
};

constexpr int kMinRamThresholdPercent = 30;
constexpr int kMaxRamThresholdPercent = 95;
constexpr int kMinIntervalMinutes = 1;
constexpr int kMaxIntervalMinutes = 120;

struct AutoOptimizeSettings {
    bool startWithWindows = false;
    bool minimizeToTray = true;
    bool autoCleanOnThreshold = true;
    int ramThresholdPercent = 80;
    bool autoCleanIntervalEnabled = false;
    int intervalMinutes = 5;
    bool showFpsOverlay = false; // Contador de FPS verde, arriba a la izquierda
    bool shutdownProtectionEnabled = true; // Activada por defecto: mientras esté activa, no se puede apagar/reiniciar el equipo
};

using ProgressCallback = std::function<void(float progress, const std::wstring& statusText)>;

MemoryStats GetMemoryStats();
SystemSessionInfo GetSystemSessionInfo();

AutoOptimizeSettings LoadAutoSettings();
void SaveAutoSettings(const AutoOptimizeSettings& settings);
// Registra/elimina una tarea del Programador de tareas con privilegios
// máximos que inicia el programa (minimizado) al iniciar sesión.
bool SetStartWithWindows(bool enabled);

// Letras de unidades fijas (disco local) disponibles en el equipo, p. ej. {'C','D'}.
// Siempre devuelve al menos una entrada.
std::vector<wchar_t> GetFixedDriveLetters();

// Habilita el privilegio SE_SHUTDOWN_NAME en el token del proceso actual.
// Hace falta antes de llamar a ExitWindowsEx para apagar/reiniciar, incluso
// cuando el proceso ya se ejecuta como administrador.
bool EnableShutdownPrivilege();

OptimizeResult RunOptimizeTask(
    OptimizeTask task,
    bool dryRun,
    wchar_t driveLetter,
    const ProgressCallback& onProgress);
