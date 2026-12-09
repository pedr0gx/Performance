#include "FpsMonitor.h"

#include <evntcons.h>
#include <evntrace.h>

#include <algorithm>
#include <deque>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fps {
namespace {

// {CA11C036-0102-4A2D-A6AD-F03CFED5D3C9}: proveedor ETW estable y documentado
// de Microsoft para los eventos de DXGI (Present de Direct3D 9/10/11/12).
constexpr GUID kDxgiProviderGuid = {
    0xCA11C036, 0x0102, 0x4A2D, {0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9}};

constexpr wchar_t kSessionName[] = L"SystemOfPerformance_FpsTrace";
constexpr ULONGLONG kWindowMs = 1000;    // ventana para contar fotogramas por segundo
constexpr ULONGLONG kStaleMs = 1500;     // sin eventos nuevos en este tiempo = "sin datos"
constexpr int kMinSamplesToCount = 8;    // ruido: con menos de esto no se considera "Present"

struct DescriptorKey {
    USHORT id;
    UCHAR version;
    UCHAR opcode;
    bool operator==(const DescriptorKey& o) const {
        return id == o.id && version == o.version && opcode == o.opcode;
    }
};
struct DescriptorKeyHash {
    size_t operator()(const DescriptorKey& k) const {
        return (static_cast<size_t>(k.id) << 16) ^ (static_cast<size_t>(k.version) << 8) ^ k.opcode;
    }
};

struct ProcessTicks {
    std::unordered_map<DescriptorKey, std::deque<ULONGLONG>, DescriptorKeyHash> byDescriptor;
    ULONGLONG lastSeenMs = 0;
};

std::mutex g_mutex;
std::unordered_map<DWORD, ProcessTicks> g_byPid;

TRACEHANDLE g_sessionHandle = 0;
TRACEHANDLE g_consumerHandle = 0;
std::thread g_consumerThread;
bool g_running = false;

// Diagnóstico: por qué no arrancó (si no arrancó) y cuánta actividad se ha visto.
DWORD g_startErrorCode = 0;
std::wstring g_startStage;
ULONGLONG g_totalEventsEver = 0;

std::wstring GetProcessNameSafe(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"?";
    wchar_t buf[MAX_PATH]{};
    DWORD size = static_cast<DWORD>(std::size(buf));
    std::wstring name = L"?";
    if (QueryFullProcessImageNameW(h, 0, buf, &size)) {
        const std::wstring full(buf, size);
        const size_t slash = full.find_last_of(L'\\');
        name = (slash == std::wstring::npos) ? full : full.substr(slash + 1);
    }
    CloseHandle(h);
    return name;
}

void TrimOld(std::deque<ULONGLONG>& ticks, ULONGLONG now, ULONGLONG windowMs) {
    while (!ticks.empty() && now - ticks.front() > windowMs) {
        ticks.pop_front();
    }
}

void WINAPI OnEventRecord(PEVENT_RECORD ev) {
    if (!IsEqualGUID(ev->EventHeader.ProviderId, kDxgiProviderGuid)) {
        return;
    }
    const DWORD pid = ev->EventHeader.ProcessId;
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return;
    }
    const ULONGLONG now = GetTickCount64();
    const DescriptorKey key{ev->EventHeader.EventDescriptor.Id, ev->EventHeader.EventDescriptor.Version,
                             ev->EventHeader.EventDescriptor.Opcode};

    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_totalEventsEver;

    ProcessTicks& proc = g_byPid[pid];
    proc.lastSeenMs = now;
    std::deque<ULONGLONG>& ticks = proc.byDescriptor[key];
    ticks.push_back(now);
    TrimOld(ticks, now, kWindowMs);

    // Evita crecer sin límite si muchos procesos distintos tocan DXGI a lo largo
    // de una sesión larga (abrir y cerrar varios juegos, por ejemplo).
    if (g_byPid.size() > 64) {
        for (auto it = g_byPid.begin(); it != g_byPid.end();) {
            if (now - it->second.lastSeenMs > 5000) {
                it = g_byPid.erase(it);
            } else {
                ++it;
            }
        }
    }
}

void ConsumerThreadProc() {
    EVENT_TRACE_LOGFILEW logFile{};
    logFile.LoggerName = const_cast<LPWSTR>(kSessionName);
    logFile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    logFile.EventRecordCallback = &OnEventRecord;

    g_consumerHandle = OpenTraceW(&logFile);
    if (g_consumerHandle == INVALID_PROCESSTRACE_HANDLE) {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_startErrorCode = GetLastError();
        g_startStage = L"OpenTrace";
        return;
    }

    // Bloquea hasta que Stop() cierre la sesión (eso hace que ProcessTrace retorne).
    ProcessTrace(&g_consumerHandle, 1, nullptr, nullptr);
    CloseTrace(g_consumerHandle);
    g_consumerHandle = 0;
}

// De todos los tipos de evento DXGI vistos para este proceso, el más frecuente
// en el último segundo es, por definición, "Present" (nada más en ese
// proveedor se repite decenas de veces por segundo de forma sostenida).
int BestGuessFpsForPid(DWORD pid, ULONGLONG now) {
    auto it = g_byPid.find(pid);
    if (it == g_byPid.end()) return -1;
    if (now - it->second.lastSeenMs > kStaleMs) return -1;

    int best = 0;
    for (auto& [key, ticks] : it->second.byDescriptor) {
        TrimOld(ticks, now, kWindowMs);
        best = std::max(best, static_cast<int>(ticks.size()));
    }
    return (best >= kMinSamplesToCount) ? best : -1;
}

} // namespace

void Start() {
    if (g_running) return;

    g_startErrorCode = 0;
    g_startStage.clear();

    // Por si quedó una sesión huérfana de una ejecución anterior que no cerró bien.
    {
        std::vector<BYTE> cleanupBuf(sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName), 0);
        auto* cleanupProps = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(cleanupBuf.data());
        cleanupProps->Wnode.BufferSize = static_cast<ULONG>(cleanupBuf.size());
        cleanupProps->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
        ControlTraceW(0, kSessionName, cleanupProps, EVENT_TRACE_CONTROL_STOP);
    }

    const ULONG bufSize = sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName);
    std::vector<BYTE> propsBuf(bufSize, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(propsBuf.data());
    props->Wnode.BufferSize = bufSize;
    props->Wnode.ClientContext = 1; // QPC (resolución del timestamp; no se usa directamente aquí)
    props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    props->BufferSize = 64;   // KB por búfer
    props->MinimumBuffers = 4;
    props->MaximumBuffers = 32;
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

    const ULONG startRc = StartTraceW(&g_sessionHandle, kSessionName, props);
    if (startRc != ERROR_SUCCESS) {
        g_sessionHandle = 0;
        g_startErrorCode = startRc;
        g_startStage = L"StartTrace";
        return;
    }

    ENABLE_TRACE_PARAMETERS params{};
    params.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
    // Nivel VERBOSE (el más permisivo): Present es un evento muy frecuente y
    // Windows suele marcar ese tipo de eventos como "verbose"; con un nivel
    // más estricto (p. ej. "Information") el proveedor los descarta todos.
    const ULONG enableRc = EnableTraceEx2(
        g_sessionHandle, &kDxgiProviderGuid, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
        TRACE_LEVEL_VERBOSE, 0, 0, 0, &params);
    if (enableRc != ERROR_SUCCESS) {
        ControlTraceW(g_sessionHandle, kSessionName, props, EVENT_TRACE_CONTROL_STOP);
        g_sessionHandle = 0;
        g_startErrorCode = enableRc;
        g_startStage = L"EnableTrace";
        return;
    }

    g_running = true;
    g_consumerThread = std::thread(ConsumerThreadProc);
}

void Stop() {
    if (!g_running) return;
    g_running = false;

    const ULONG bufSize = sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName);
    std::vector<BYTE> propsBuf(bufSize, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(propsBuf.data());
    props->Wnode.BufferSize = bufSize;
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    ControlTraceW(g_sessionHandle, kSessionName, props, EVENT_TRACE_CONTROL_STOP);
    g_sessionHandle = 0;

    if (g_consumerThread.joinable()) {
        g_consumerThread.join();
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_byPid.clear();
}

int GetForegroundFps() {
    if (!g_running) return -1;

    const HWND fg = GetForegroundWindow();
    if (!fg) return -1;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == 0) return -1;

    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(g_mutex);
    return BestGuessFpsForPid(pid, now);
}

std::wstring GetDiagnosticsText() {
    std::lock_guard<std::mutex> lock(g_mutex);

    if (!g_running) {
        if (g_startErrorCode != 0) {
            return L"No se pudo iniciar (" + g_startStage + L", código " + std::to_wstring(g_startErrorCode) + L")";
        }
        return L"Iniciando...";
    }

    if (g_totalEventsEver == 0) {
        return L"Activo, esperando datos de DXGI...";
    }

    const HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);

    const ULONGLONG now = GetTickCount64();
    const int fgFps = (fgPid != 0) ? BestGuessFpsForPid(fgPid, now) : -1;
    if (fgFps >= 0) {
        return L"Mostrando " + std::to_wstring(fgFps) + L" FPS de " + GetProcessNameSafe(fgPid);
    }

    // No hay datos de la ventana activa: busca si hay actividad en otro proceso
    // (ayuda a saber si el rastreo funciona pero detecta el proceso equivocado).
    DWORD bestPid = 0;
    int bestCount = 0;
    for (auto& [pid, proc] : g_byPid) {
        const int c = BestGuessFpsForPid(pid, now);
        if (c > bestCount) {
            bestCount = c;
            bestPid = pid;
        }
    }
    if (bestPid != 0) {
        return L"Detecta " + std::to_wstring(bestCount) + L" FPS en " + GetProcessNameSafe(bestPid) +
               L" (no es la ventana activa)";
    }

    return L"Activo, sin datos del juego en primer plano";
}

} // namespace fps
