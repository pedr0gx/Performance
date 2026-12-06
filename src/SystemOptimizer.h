#pragma once

#include <cstdint>
#include <functional>
#include <string>

enum class OptimizeTask {
    FreeRam = 0,
    CleanTempFiles = 1,
    CleanAutoStart = 2,
    CleanEventLogs = 3,
    OptimizeExplorer = 4,
    OptimizeAll = 5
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
};

using ProgressCallback = std::function<void(float progress, const std::wstring& statusText)>;

MemoryStats GetMemoryStats();
SystemSessionInfo GetSystemSessionInfo();

AutoOptimizeSettings LoadAutoSettings();
void SaveAutoSettings(const AutoOptimizeSettings& settings);
// Registra/elimina una tarea del Programador de tareas con privilegios
// máximos que inicia el programa (minimizado) al iniciar sesión.
bool SetStartWithWindows(bool enabled);

OptimizeResult RunOptimizeTask(
    OptimizeTask task,
    bool dryRun,
    const ProgressCallback& onProgress);
