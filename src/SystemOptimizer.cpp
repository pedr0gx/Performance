#include "SystemOptimizer.h"

#define SECURITY_WIN32
#include <windows.h>
#include <knownfolders.h>
#include <psapi.h>
#include <security.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "oleaut32.lib")

namespace fs = std::filesystem;

namespace {

std::wstring FormatBytesMB(uint64_t bytes) {
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    std::wostringstream oss;
    oss << std::fixed << std::setprecision(mb >= 100.0 ? 0 : 1) << mb << L" MB";
    return oss.str();
}

std::wstring QueryUserNameEx(EXTENDED_NAME_FORMAT format) {
    ULONG size = 0;
    GetUserNameExW(format, nullptr, &size);
    if (size == 0) {
        return {};
    }
    std::vector<wchar_t> buf(size);
    if (!GetUserNameExW(format, buf.data(), &size)) {
        return {};
    }
    return std::wstring(buf.data());
}

bool CheckIsAdministrator() {
    BOOL isAdmin = FALSE;
    SID_IDENTIFIER_AUTHORITY ntAuthority = SECURITY_NT_AUTHORITY;
    PSID adminGroup = nullptr;
    if (AllocateAndInitializeSid(
            &ntAuthority, 2,
            SECURITY_BUILTIN_DOMAIN_RID,
            DOMAIN_ALIAS_RID_ADMINS,
            0, 0, 0, 0, 0, 0,
            &adminGroup)) {
        CheckTokenMembership(nullptr, adminGroup, &isAdmin);
        FreeSid(adminGroup);
    }
    return isAdmin != FALSE;
}

std::wstring GetUserTempDir() {
    wchar_t buf[MAX_PATH]{};
    const DWORD len = GetTempPathW(static_cast<DWORD>(std::size(buf)), buf);
    if (len > 0 && len < std::size(buf)) {
        return std::wstring(buf);
    }
    wchar_t* userProfile = nullptr;
    size_t envLen = 0;
    if (_wdupenv_s(&userProfile, &envLen, L"USERPROFILE") == 0 && userProfile != nullptr) {
        std::wstring result = std::wstring(userProfile) + L"\\AppData\\Local\\Temp";
        free(userProfile);
        return result;
    }
    return {};
}

bool EnablePrivilege(const wchar_t* privilegeName) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }

    TOKEN_PRIVILEGES tp{};
    if (!LookupPrivilegeValueW(nullptr, privilegeName, &tp.Privileges[0].Luid)) {
        CloseHandle(token);
        return false;
    }

    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    SetLastError(ERROR_SUCCESS);
    const BOOL ok = AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(token);
    return ok && err != ERROR_NOT_ALL_ASSIGNED;
}

struct MemoryCombineInformationEx {
    HANDLE Handle;
    ULONG_PTR PagesCombined;
    ULONG Flags;
};

using NtSetSystemInformationFn = LONG(NTAPI*)(ULONG SystemInformationClass, PVOID SystemInformation, ULONG SystemInformationLength);

OptimizeResult ExecuteFreeRam(bool dryRun, const ProgressCallback& onProgress, float baseProg, float spanProg) {
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.08f, L"Preparando privilegios de memoria...");
    }

    if (dryRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        if (onProgress) {
            onProgress(baseProg + spanProg, L"RAM y caché limpiadas (modo prueba).");
        }
        return {true, L"Modo prueba: Working Set, File Cache, Standby List, Registry Cache y Combine Lists simulados."};
    }

    EnablePrivilege(SE_DEBUG_NAME);
    EnablePrivilege(SE_INCREASE_QUOTA_NAME);
    const bool hasProfPriv = EnablePrivilege(SE_PROF_SINGLE_PROCESS_NAME);

    const MemoryStats before = GetMemoryStats();
    bool needsAdminForCache = !hasProfPriv;

    // 1. Working Set de procesos (EmptyWorkingSet)
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    std::vector<DWORD> pids;
    if (snapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        const DWORD selfPid = GetCurrentProcessId();
        if (Process32FirstW(snapshot, &pe)) {
            do {
                if (pe.th32ProcessID > 4 && pe.th32ProcessID != selfPid) {
                    pids.push_back(pe.th32ProcessID);
                }
            } while (Process32NextW(snapshot, &pe));
        }
        CloseHandle(snapshot);
    }

    size_t trimmed = 0;
    const size_t total = pids.size();
    for (size_t i = 0; i < total; ++i) {
        HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[i]);
        if (hProc) {
            if (EmptyWorkingSet(hProc)) {
                ++trimmed;
            }
            CloseHandle(hProc);
        }
        if (onProgress && (i % 15 == 0 || i + 1 == total)) {
            const float ratio = total > 0 ? static_cast<float>(i + 1) / static_cast<float>(total) : 1.0f;
            onProgress(baseProg + spanProg * (0.10f + 0.35f * ratio), L"Limpiando Working Set de procesos...");
        }
    }

    // 2. Modified File Cache (FlushFileBuffers en discos locales)
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.50f, L"Vaciando Modified File Cache...");
    }
    wchar_t drives[512]{};
    const DWORD drivesLen = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drives)) - 1, drives);
    if (drivesLen > 0) {
        for (const wchar_t* drv = drives; *drv != L'\0'; drv += wcslen(drv) + 1) {
            if (GetDriveTypeW(drv) == DRIVE_FIXED) {
                wchar_t volPath[16]{};
                swprintf_s(volPath, L"\\\\.\\%c:", drv[0]);
                HANDLE hVol = CreateFileW(
                    volPath,
                    GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr,
                    OPEN_EXISTING,
                    0,
                    nullptr);
                if (hVol != INVALID_HANDLE_VALUE) {
                    FlushFileBuffers(hVol);
                    CloseHandle(hVol);
                }
            }
        }
    }

    // 3. System File Cache
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.62f, L"Limpiando System File Cache...");
    }
    if (!SetSystemFileCacheSize(static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0)) {
        if (GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_PRIVILEGE_NOT_HELD) {
            needsAdminForCache = true;
        }
    }

    // 4. Native NtSetSystemInformation memory list & cache cleanups
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto ntSetSysInfo = ntdll
        ? reinterpret_cast<NtSetSystemInformationFn>(GetProcAddress(ntdll, "NtSetSystemInformation"))
        : nullptr;

    size_t cacheOpsOk = 0;
    if (ntSetSysInfo) {
        constexpr ULONG SystemMemoryListInformation = 80;
        constexpr ULONG SystemCombinePhysicalMemoryInformation = 130;
        constexpr ULONG SystemRegistryReconciliationInformation = 155;
        constexpr LONG STATUS_PRIVILEGE_NOT_HELD_NT = static_cast<LONG>(0xC0000061L);

        // 4a. Working Set (System-wide)
        ULONG cmd = 2; // MemoryEmptyWorkingSets
        LONG st = ntSetSysInfo(SystemMemoryListInformation, &cmd, sizeof(cmd));
        if (st >= 0) ++cacheOpsOk;
        else if (st == STATUS_PRIVILEGE_NOT_HELD_NT) needsAdminForCache = true;

        // 4b. Standby List (without priority)
        if (onProgress) {
            onProgress(baseProg + spanProg * 0.74f, L"Limpiando Standby List (baja prioridad)...");
        }
        cmd = 5; // MemoryPurgeLowPriorityStandbyList
        st = ntSetSysInfo(SystemMemoryListInformation, &cmd, sizeof(cmd));
        if (st >= 0) ++cacheOpsOk;
        else if (st == STATUS_PRIVILEGE_NOT_HELD_NT) needsAdminForCache = true;

        // 4c. Standby List ("En caché" del Administrador de tareas)
        if (onProgress) {
            onProgress(baseProg + spanProg * 0.84f, L"Limpiando caché Standby de RAM...");
        }
        cmd = 4; // MemoryPurgeStandbyList
        st = ntSetSysInfo(SystemMemoryListInformation, &cmd, sizeof(cmd));
        if (st >= 0) ++cacheOpsOk;
        else if (st == STATUS_PRIVILEGE_NOT_HELD_NT) needsAdminForCache = true;

        // 4d. Registry Cache (Win 8.1+)
        if (onProgress) {
            onProgress(baseProg + spanProg * 0.92f, L"Limpiando Registry Cache y combinando memoria...");
        }
        st = ntSetSysInfo(SystemRegistryReconciliationInformation, nullptr, 0);
        if (st >= 0) ++cacheOpsOk;

        // 4e. Combine Memory Lists (Win 10+)
        MemoryCombineInformationEx combineInfo{};
        st = ntSetSysInfo(SystemCombinePhysicalMemoryInformation, &combineInfo, sizeof(combineInfo));
        if (st >= 0) ++cacheOpsOk;
    }

    if (onProgress) {
        onProgress(baseProg + spanProg, L"Memoria RAM y caché optimizadas.");
    }

    const MemoryStats after = GetMemoryStats();
    const uint64_t freed = (after.availBytes > before.availBytes) ? (after.availBytes - before.availBytes) : 0;

    std::wstring msg = L"RAM y caché limpiadas (" + std::to_wstring(trimmed) + L" procesos";
    if (freed > 0) {
        msg += L", +" + FormatBytesMB(freed) + L" disponibles";
    }
    if (needsAdminForCache && cacheOpsOk == 0) {
        msg += L"; ejecuta como Admin para caché Standby";
    }
    msg += L").";
    return {true, msg};
}

OptimizeResult ExecuteCleanTempFiles(bool dryRun, const ProgressCallback& onProgress, float baseProg, float spanProg) {
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.10f, L"Escaneando archivos temporales...");
    }

    if (dryRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        if (onProgress) {
            onProgress(baseProg + spanProg, L"Archivos temporales limpiados (modo prueba).");
        }
        return {true, L"Modo prueba: limpieza de archivos temporales simulada."};
    }

    std::vector<fs::path> targets = {
        L"C:\\Windows\\Temp",
        L"C:\\Windows\\Prefetch"
    };
    const std::wstring userTemp = GetUserTempDir();
    if (!userTemp.empty()) {
        targets.emplace_back(userTemp);
    }

    uint64_t deletedFiles = 0;
    uint64_t freedBytes = 0;

    for (size_t idx = 0; idx < targets.size(); ++idx) {
        if (onProgress) {
            const float ratio = static_cast<float>(idx) / static_cast<float>(targets.size());
            onProgress(baseProg + spanProg * (0.15f + 0.75f * ratio), L"Limpiando archivos temporales...");
        }

        std::error_code ec;
        if (!fs::exists(targets[idx], ec) || !fs::is_directory(targets[idx], ec)) {
            continue;
        }

        fs::directory_iterator it(targets[idx], fs::directory_options::skip_permission_denied, ec);
        const fs::directory_iterator end;
        for (; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }
            std::error_code fileEc;
            if (it->is_regular_file(fileEc)) {
                const uint64_t sz = it->file_size(fileEc);
                if (fs::remove(it->path(), fileEc) && !fileEc) {
                    ++deletedFiles;
                    freedBytes += sz;
                }
            }
        }
    }

    if (onProgress) {
        onProgress(baseProg + spanProg, L"Temporales limpiados.");
    }

    std::wstring msg = L"Temporales limpiados: " + std::to_wstring(deletedFiles) +
        L" archivos (" + FormatBytesMB(freedBytes) + L" liberados).";
    return {true, msg};
}

size_t CleanRegistryRunKey(HKEY root, const wchar_t* subKey, REGSAM extraFlags, bool preserveSelf, bool& outAccessDenied) {
    HKEY hKey = nullptr;
    const LONG openRes = RegOpenKeyExW(
        root,
        subKey,
        0,
        KEY_READ | KEY_WRITE | extraFlags,
        &hKey);

    if (openRes == ERROR_FILE_NOT_FOUND) {
        return 0;
    }
    if (openRes == ERROR_ACCESS_DENIED) {
        outAccessDenied = true;
        return 0;
    }
    if (openRes != ERROR_SUCCESS) {
        return 0;
    }

    std::vector<std::wstring> valueNames;
    DWORD index = 0;
    wchar_t nameBuf[16384]{};
    for (;;) {
        DWORD nameLen = static_cast<DWORD>(std::size(nameBuf));
        const LONG enumRes = RegEnumValueW(hKey, index, nameBuf, &nameLen, nullptr, nullptr, nullptr, nullptr);
        if (enumRes == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (enumRes == ERROR_SUCCESS) {
            std::wstring valName(nameBuf, nameLen);
            if (!(preserveSelf && _wcsicmp(valName.c_str(), L"SystemOfPerformance") == 0)) {
                valueNames.push_back(std::move(valName));
            }
        }
        ++index;
    }

    size_t removed = 0;
    for (const auto& name : valueNames) {
        if (RegDeleteValueW(hKey, name.c_str()) == ERROR_SUCCESS) {
            ++removed;
        }
    }
    RegCloseKey(hKey);
    return removed;
}

size_t CleanStartupFolder(REFKNOWNFOLDERID folderId, bool& outAccessDenied) {
    PWSTR rawPath = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, 0, nullptr, &rawPath)) || rawPath == nullptr) {
        return 0;
    }
    const fs::path startupDir(rawPath);
    CoTaskMemFree(rawPath);

    std::error_code ec;
    if (!fs::exists(startupDir, ec) || !fs::is_directory(startupDir, ec)) {
        return 0;
    }

    size_t removed = 0;
    fs::directory_iterator it(startupDir, fs::directory_options::skip_permission_denied, ec);
    const fs::directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        const std::wstring filename = it->path().filename().wstring();
        if (_wcsicmp(filename.c_str(), L"desktop.ini") == 0) {
            continue;
        }
        std::error_code rmEc;
        if (fs::is_regular_file(it->path(), rmEc) || fs::is_symlink(it->path(), rmEc)) {
            if (fs::remove(it->path(), rmEc) && !rmEc) {
                ++removed;
            } else if (rmEc.value() == ERROR_ACCESS_DENIED) {
                outAccessDenied = true;
            }
        }
    }
    return removed;
}

OptimizeResult ExecuteCleanAutoStart(bool dryRun, const ProgressCallback& onProgress, float baseProg, float spanProg) {
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.20f, L"Eliminando programas de inicio de Windows...");
    }

    if (dryRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (onProgress) {
            onProgress(baseProg + spanProg, L"AutoStart limpiado (modo prueba).");
        }
        return {true, L"Modo prueba: limpieza total de inicio automático (HKCU/HKLM/Startup) simulada."};
    }

    bool accessDenied = false;
    size_t removed = 0;
    const bool preserveSelf = LoadAutoSettings().startWithWindows;

    removed += CleanRegistryRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, preserveSelf, accessDenied);
    removed += CleanRegistryRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", 0, false, accessDenied);
    removed += CleanRegistryRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", 0, preserveSelf, accessDenied);
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.50f, L"Limpiando inicio global del sistema...");
    }

    removed += CleanRegistryRunKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY, false, accessDenied);
    removed += CleanRegistryRunKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", KEY_WOW64_64KEY, false, accessDenied);
    removed += CleanRegistryRunKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", 0, false, accessDenied);
    removed += CleanRegistryRunKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", KEY_WOW64_64KEY, false, accessDenied);

    if (onProgress) {
        onProgress(baseProg + spanProg * 0.80f, L"Limpiando carpetas de Inicio...");
    }

    removed += CleanStartupFolder(FOLDERID_Startup, accessDenied);
    removed += CleanStartupFolder(FOLDERID_CommonStartup, accessDenied);

    if (onProgress) {
        onProgress(baseProg + spanProg, L"AutoStart limpiado.");
    }

    std::wstring msg = L"Inicio automático limpiado (" + std::to_wstring(removed) + L" elementos eliminados";
    if (accessDenied) {
        msg += L"; ejecuta como Admin para globales";
    }
    msg += L").";
    return {true, msg};
}

OptimizeResult ExecuteCleanEventLogs(bool dryRun, const ProgressCallback& onProgress, float baseProg, float spanProg) {
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.15f, L"Limpiando registros de eventos de Windows...");
    }

    if (dryRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (onProgress) {
            onProgress(baseProg + spanProg, L"Registros limpiados (modo prueba).");
        }
        return {true, L"Modo prueba: limpieza de registros de Windows simulada."};
    }

    const wchar_t* eventLogs[] = {
        L"Windows PowerShell",
        L"Application",
        L"Security",
        L"Setup",
        L"Microsoft Office Alerts",
        L"OAlerts",
        L"Aplicación",
        L"Seguridad",
        L"Instalación",
        L"Sistema",
        L"System"
    };

    size_t cleared = 0;
    bool accessDenied = false;
    const size_t count = std::size(eventLogs);

    for (size_t i = 0; i < count; ++i) {
        HANDLE hLog = OpenEventLogW(nullptr, eventLogs[i]);
        if (hLog) {
            if (ClearEventLogW(hLog, nullptr)) {
                ++cleared;
            } else if (GetLastError() == ERROR_ACCESS_DENIED) {
                accessDenied = true;
            }
            CloseEventLog(hLog);
        } else if (GetLastError() == ERROR_ACCESS_DENIED) {
            accessDenied = true;
        }

        if (onProgress) {
            const float ratio = static_cast<float>(i + 1) / static_cast<float>(count);
            onProgress(baseProg + spanProg * (0.20f + 0.78f * ratio), L"Limpiando registros de Windows...");
        }
    }

    if (cleared == 0 && accessDenied) {
        return {false, L"Se requieren permisos de Administrador para limpiar los registros."};
    }

    return {true, L"Registros de Windows limpiados (" + std::to_wstring(cleared) + L" registros)."};
}

bool SetRegDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD value, size_t& applied, bool& accessDenied) {
    HKEY hKey = nullptr;
    const LONG openRes = RegCreateKeyExW(
        root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr);
    if (openRes == ERROR_ACCESS_DENIED) {
        accessDenied = true;
        return false;
    }
    if (openRes != ERROR_SUCCESS) {
        return false;
    }
    const LONG setRes = RegSetValueExW(
        hKey, name, 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hKey);
    if (setRes == ERROR_SUCCESS) {
        ++applied;
        return true;
    }
    if (setRes == ERROR_ACCESS_DENIED) {
        accessDenied = true;
    }
    return false;
}

bool SetRegSz(HKEY root, const wchar_t* subKey, const wchar_t* name, const wchar_t* value, size_t& applied, bool& accessDenied) {
    HKEY hKey = nullptr;
    const LONG openRes = RegCreateKeyExW(
        root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr);
    if (openRes == ERROR_ACCESS_DENIED) {
        accessDenied = true;
        return false;
    }
    if (openRes != ERROR_SUCCESS) {
        return false;
    }
    const DWORD byteSize = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    const LONG setRes = RegSetValueExW(
        hKey, name, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value), byteSize);
    RegCloseKey(hKey);
    if (setRes == ERROR_SUCCESS) {
        ++applied;
        return true;
    }
    if (setRes == ERROR_ACCESS_DENIED) {
        accessDenied = true;
    }
    return false;
}

bool SetRegBinary(HKEY root, const wchar_t* subKey, const wchar_t* name, const BYTE* data, DWORD size, size_t& applied, bool& accessDenied) {
    HKEY hKey = nullptr;
    const LONG openRes = RegCreateKeyExW(
        root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &hKey, nullptr);
    if (openRes == ERROR_ACCESS_DENIED) {
        accessDenied = true;
        return false;
    }
    if (openRes != ERROR_SUCCESS) {
        return false;
    }
    const LONG setRes = RegSetValueExW(hKey, name, 0, REG_BINARY, data, size);
    RegCloseKey(hKey);
    if (setRes == ERROR_SUCCESS) {
        ++applied;
        return true;
    }
    if (setRes == ERROR_ACCESS_DENIED) {
        accessDenied = true;
    }
    return false;
}

OptimizeResult ExecuteOptimizeExplorer(bool dryRun, const ProgressCallback& onProgress, float baseProg, float spanProg) {
    if (onProgress) {
        onProgress(baseProg + spanProg * 0.15f, L"Aplicando ajustes de rendimiento y latencia...");
    }

    if (dryRun) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (onProgress) {
            onProgress(baseProg + spanProg, L"Ajustes de rendimiento aplicados (modo prueba).");
        }
        return {true, L"Modo prueba: optimizaciones de Explorador, Mouse, Red, Memoria y CPU simuladas."};
    }

    size_t applied = 0;
    bool accessDenied = false;

    // 1. Explorador de Windows
    SetRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"SeparateProcess", 1, applied, accessDenied);
    SetRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"NoNetCrawling", 1, applied, accessDenied);
    SetRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer", L"NoLowDiskSpaceChecks", 1, applied, accessDenied);

    // 2. Aceleración del Mouse
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"MouseSensitivity", L"20", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"MouseSpeed", L"2", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"MouseThreshold1", L"1", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Mouse", L"MouseThreshold2", L"2", applied, accessDenied);

    // 3. Efectos visuales y respuesta del Escritorio / Menú Inicio
    SetRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VisualEffects", L"VisualFXSetting", 2, applied, accessDenied);
    const BYTE userPrefMask[] = {0x90, 0x12, 0x03, 0x80, 0x10, 0x00, 0x00, 0x00};
    SetRegBinary(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"UserPreferencesMask", userPrefMask, sizeof(userPrefMask), applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"DragFullWindows", L"0", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"MenuShowDelay", L"0", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"ForegroundFlashCount", L"1", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WaitToKillAppTimeout", L"2000", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"HungAppTimeout", L"1000", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"LowLevelHooksTimeout", L"1000", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"AutoEndTasks", L"1", applied, accessDenied);
    SetRegSz(HKEY_CURRENT_USER, L"Control Panel\\Desktop\\WindowMetrics", L"MinAnimate", L"0", applied, accessDenied);

    SystemParametersInfoW(SPI_SETMENUSHOWDELAY, 0, nullptr, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);

    if (onProgress) {
        onProgress(baseProg + spanProg * 0.55f, L"Optimizando Red, Memoria, CPU y Servicios...");
    }

    // 4. Desactivar retraso del inicio
    SetRegDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Serialize", L"StartupDelayInMSec", 0, applied, accessDenied);

    // 5. Optimizar velocidad de internet (TCP/IP)
    SetRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters", L"TcpAckFrequency", 1, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters", L"TCPNoDelay", 1, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters", L"TcpDelAckTicks", 0, applied, accessDenied);

    // 6. Optimización de memoria y CPU
    constexpr wchar_t kMemMgmt[] = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management";
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"LargeSystemCache", 1, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"ClearPageFileAtShutdown", 0, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"IoPageLockLimit", 0x40000000, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"DisablePagingExecutive", 1, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"SecondLevelDataCache", 0x00000100, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"EnablePrefetcher", 3, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"EnableSuperfetch", 3, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, kMemMgmt, L"SystemPages", 0, applied, accessDenied);

    // 7. Servicios y latencia del sistema
    SetRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\WSearch", L"Start", 4, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\Maps", L"AutoUpdateEnabled", 0, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio", L"SystemResponsiveness", 1, applied, accessDenied);
    SetRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\PriorityControl", L"Win32PrioritySeparation", 0x00000028, applied, accessDenied);

    if (onProgress) {
        onProgress(baseProg + spanProg, L"Optimizaciones avanzadas aplicadas.");
    }

    std::wstring msg = L"Ajustes aplicados (" + std::to_wstring(applied) + L" parámetros";
    if (accessDenied) {
        msg += L"; ejecuta como Admin para HKLM";
    }
    msg += L").";
    return {applied > 0, msg};
}

} // namespace

MemoryStats GetMemoryStats() {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) {
        return {};
    }
    return {
        ms.ullTotalPhys,
        ms.ullAvailPhys,
        static_cast<uint32_t>(ms.dwMemoryLoad)
    };
}

SystemSessionInfo GetSystemSessionInfo() {
    SystemSessionInfo info;

    info.displayName = QueryUserNameEx(NameDisplay);
    if (info.displayName.empty()) {
        wchar_t userBuf[256]{};
        DWORD len = static_cast<DWORD>(std::size(userBuf));
        if (GetUserNameW(userBuf, &len)) {
            info.displayName = userBuf;
        } else {
            info.displayName = L"Usuario de Windows";
        }
    }

    wchar_t compBuf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD compLen = static_cast<DWORD>(std::size(compBuf));
    if (GetComputerNameW(compBuf, &compLen)) {
        info.computerName = compBuf;
    } else {
        info.computerName = L"Equipo local";
    }

    info.isAdmin = CheckIsAdministrator();
    return info;
}

namespace {
constexpr wchar_t kSettingsRegPath[] = L"Software\\PedroGonzalez\\SystemOfPerformance";
constexpr wchar_t kRunRegPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"SystemOfPerformance";
constexpr wchar_t kStartupTaskName[] = L"SystemOfPerformance_AutoStart";

using Microsoft::WRL::ComPtr;

// BSTR con liberación automática.
class ScopedBstr {
public:
    explicit ScopedBstr(const wchar_t* text) : m_bstr(SysAllocString(text)) {}
    ~ScopedBstr() { SysFreeString(m_bstr); }
    ScopedBstr(const ScopedBstr&) = delete;
    ScopedBstr& operator=(const ScopedBstr&) = delete;
    operator BSTR() const { return m_bstr; }
    bool valid() const { return m_bstr != nullptr; }
private:
    BSTR m_bstr;
};

// Inicializa COM si el hilo actual aún no lo tiene (p. ej. el hilo de trabajo).
class ScopedComInit {
public:
    ScopedComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        m_uninit = SUCCEEDED(hr); // S_OK o S_FALSE requieren CoUninitialize
    }
    ~ScopedComInit() {
        if (m_uninit) CoUninitialize();
    }
    ScopedComInit(const ScopedComInit&) = delete;
    ScopedComInit& operator=(const ScopedComInit&) = delete;
private:
    bool m_uninit = false;
};

bool ConnectTaskRootFolder(ComPtr<ITaskService>& service, ComPtr<ITaskFolder>& root) {
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service)))) {
        return false;
    }
    VARIANT empty;
    VariantInit(&empty);
    if (FAILED(service->Connect(empty, empty, empty, empty))) {
        return false;
    }
    ScopedBstr rootPath(L"\\");
    return SUCCEEDED(service->GetFolder(rootPath, &root));
}

bool StartupTaskExists() {
    ScopedComInit com;
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> root;
    if (!ConnectTaskRootFolder(service, root)) return false;
    ComPtr<IRegisteredTask> task;
    ScopedBstr name(kStartupTaskName);
    return SUCCEEDED(root->GetTask(name, &task));
}

bool LegacyRunValueExists() {
    bool exists = false;
    HKEY hRun = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_READ, &hRun) == ERROR_SUCCESS) {
        exists = RegQueryValueExW(hRun, kRunValueName, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
        RegCloseKey(hRun);
    }
    return exists;
}

// La clave Run no sirve para programas con requireAdministrator: Windows
// los omite al iniciar sesión. Se elimina el valor antiguo si existe.
void RemoveLegacyRunValue() {
    HKEY hRun = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunRegPath, 0, KEY_SET_VALUE, &hRun) == ERROR_SUCCESS) {
        RegDeleteValueW(hRun, kRunValueName);
        RegCloseKey(hRun);
    }
}

bool RegisterStartupTask() {
    wchar_t exePath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    if (len == 0 || len >= std::size(exePath)) return false;
    const std::wstring workDir = fs::path(exePath).parent_path().wstring();

    const std::wstring userId = QueryUserNameEx(NameSamCompatible);
    if (userId.empty()) return false;

    ScopedComInit com;
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> root;
    if (!ConnectTaskRootFolder(service, root)) return false;

    ComPtr<ITaskDefinition> def;
    if (FAILED(service->NewTask(0, &def))) return false;

    ComPtr<IRegistrationInfo> regInfo;
    if (SUCCEEDED(def->get_RegistrationInfo(&regInfo))) {
        ScopedBstr author(L"Pedro Gonzalez");
        ScopedBstr desc(L"Inicia System Of Performance como administrador al iniciar sesión.");
        regInfo->put_Author(author);
        regInfo->put_Description(desc);
    }

    ComPtr<IPrincipal> principal;
    if (FAILED(def->get_Principal(&principal))) return false;
    ScopedBstr principalUser(userId.c_str());
    principal->put_UserId(principalUser);
    principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
    if (FAILED(principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST))) return false;

    ComPtr<ITaskSettings> settings;
    if (FAILED(def->get_Settings(&settings))) return false;
    ScopedBstr noLimit(L"PT0S");
    settings->put_StartWhenAvailable(VARIANT_TRUE);
    settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
    settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
    settings->put_ExecutionTimeLimit(noLimit); // sin límite (por defecto 72 h)
    settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);
    settings->put_Priority(4); // prioridad normal (por defecto 7 = baja)

    ComPtr<ITriggerCollection> triggers;
    if (FAILED(def->get_Triggers(&triggers))) return false;
    ComPtr<ITrigger> trigger;
    if (FAILED(triggers->Create(TASK_TRIGGER_LOGON, &trigger))) return false;
    ComPtr<ILogonTrigger> logonTrigger;
    if (FAILED(trigger.As(&logonTrigger))) return false;
    ScopedBstr triggerUser(userId.c_str());
    ScopedBstr delay(L"PT10S"); // margen para que el Explorador cree la bandeja
    logonTrigger->put_UserId(triggerUser);
    logonTrigger->put_Delay(delay);

    ComPtr<IActionCollection> actions;
    if (FAILED(def->get_Actions(&actions))) return false;
    ComPtr<IAction> action;
    if (FAILED(actions->Create(TASK_ACTION_EXEC, &action))) return false;
    ComPtr<IExecAction> execAction;
    if (FAILED(action.As(&execAction))) return false;
    ScopedBstr path(exePath);
    ScopedBstr args(L"--minimized");
    ScopedBstr dir(workDir.c_str());
    if (FAILED(execAction->put_Path(path))) return false;
    execAction->put_Arguments(args);
    execAction->put_WorkingDirectory(dir);

    VARIANT userVar;
    VariantInit(&userVar);
    userVar.vt = VT_BSTR;
    userVar.bstrVal = SysAllocString(userId.c_str());
    VARIANT empty;
    VariantInit(&empty);

    ComPtr<IRegisteredTask> registered;
    ScopedBstr taskName(kStartupTaskName);
    const HRESULT hr = root->RegisterTaskDefinition(
        taskName, def.Get(), TASK_CREATE_OR_UPDATE,
        userVar, empty, TASK_LOGON_INTERACTIVE_TOKEN, empty, &registered);
    VariantClear(&userVar);
    return SUCCEEDED(hr);
}

bool DeleteStartupTask() {
    ScopedComInit com;
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> root;
    if (!ConnectTaskRootFolder(service, root)) return false;
    ScopedBstr name(kStartupTaskName);
    const HRESULT hr = root->DeleteTask(name, 0);
    return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}
} // namespace

AutoOptimizeSettings LoadAutoSettings() {
    AutoOptimizeSettings s;
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsRegPath, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        auto readBool = [&](const wchar_t* name, bool& outVal) {
            DWORD val = 0;
            DWORD sz = sizeof(val);
            if (RegQueryValueExW(hKey, name, nullptr, nullptr, reinterpret_cast<BYTE*>(&val), &sz) == ERROR_SUCCESS) {
                outVal = (val != 0);
            }
        };
        auto readInt = [&](const wchar_t* name, int& outVal, int minV, int maxV) {
            DWORD val = 0;
            DWORD sz = sizeof(val);
            if (RegQueryValueExW(hKey, name, nullptr, nullptr, reinterpret_cast<BYTE*>(&val), &sz) == ERROR_SUCCESS) {
                const int iv = static_cast<int>(val);
                if (iv >= minV && iv <= maxV) {
                    outVal = iv;
                }
            }
        };

        readBool(L"StartWithWindows", s.startWithWindows);
        readBool(L"MinimizeToTray", s.minimizeToTray);
        readBool(L"AutoCleanOnThreshold", s.autoCleanOnThreshold);
        readInt(L"RamThresholdPercent", s.ramThresholdPercent, kMinRamThresholdPercent, kMaxRamThresholdPercent);
        readBool(L"AutoCleanIntervalEnabled", s.autoCleanIntervalEnabled);
        readInt(L"IntervalMinutes", s.intervalMinutes, kMinIntervalMinutes, kMaxIntervalMinutes);
        RegCloseKey(hKey);
    }

    // El estado real lo da la tarea programada (o el valor Run antiguo, que se migra).
    s.startWithWindows = StartupTaskExists() || LegacyRunValueExists();
    return s;
}

void SaveAutoSettings(const AutoOptimizeSettings& s) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER, kSettingsRegPath, 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        auto writeDword = [&](const wchar_t* name, DWORD v) {
            RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
        };
        writeDword(L"StartWithWindows", s.startWithWindows ? 1 : 0);
        writeDword(L"MinimizeToTray", s.minimizeToTray ? 1 : 0);
        writeDword(L"AutoCleanOnThreshold", s.autoCleanOnThreshold ? 1 : 0);
        writeDword(L"RamThresholdPercent", static_cast<DWORD>(s.ramThresholdPercent));
        writeDword(L"AutoCleanIntervalEnabled", s.autoCleanIntervalEnabled ? 1 : 0);
        writeDword(L"IntervalMinutes", static_cast<DWORD>(s.intervalMinutes));
        RegCloseKey(hKey);
    }
}

bool SetStartWithWindows(bool enabled) {
    RemoveLegacyRunValue();
    return enabled ? RegisterStartupTask() : DeleteStartupTask();
}

OptimizeResult RunOptimizeTask(
    OptimizeTask task,
    bool dryRun,
    const ProgressCallback& onProgress) {

    switch (task) {
        case OptimizeTask::FreeRam:
            return ExecuteFreeRam(dryRun, onProgress, 0.0f, 1.0f);
        case OptimizeTask::CleanTempFiles:
            return ExecuteCleanTempFiles(dryRun, onProgress, 0.0f, 1.0f);
        case OptimizeTask::CleanAutoStart:
            return ExecuteCleanAutoStart(dryRun, onProgress, 0.0f, 1.0f);
        case OptimizeTask::CleanEventLogs:
            return ExecuteCleanEventLogs(dryRun, onProgress, 0.0f, 1.0f);
        case OptimizeTask::OptimizeExplorer:
            return ExecuteOptimizeExplorer(dryRun, onProgress, 0.0f, 1.0f);
        case OptimizeTask::OptimizeAll: {
            const OptimizeResult r1 = ExecuteFreeRam(dryRun, onProgress, 0.00f, 0.20f);
            const OptimizeResult r2 = ExecuteCleanTempFiles(dryRun, onProgress, 0.20f, 0.20f);
            const OptimizeResult r3 = ExecuteCleanAutoStart(dryRun, onProgress, 0.40f, 0.20f);
            const OptimizeResult r4 = ExecuteCleanEventLogs(dryRun, onProgress, 0.60f, 0.20f);
            const OptimizeResult r5 = ExecuteOptimizeExplorer(dryRun, onProgress, 0.80f, 0.20f);

            int okCount = (r1.success ? 1 : 0) + (r2.success ? 1 : 0) + (r3.success ? 1 : 0) +
                          (r4.success ? 1 : 0) + (r5.success ? 1 : 0);
            if (okCount == 5) {
                return {true, L"Optimización completa finalizada (5/5 módulos ejecutados)."};
            }
            if (okCount > 0) {
                return {true, L"Optimización completada (" + std::to_wstring(okCount) + L"/5 módulos; algunos requieren Admin)."};
            }
            return {false, r4.summary};
        }
    }
    return {false, L"Tarea desconocida."};
}
