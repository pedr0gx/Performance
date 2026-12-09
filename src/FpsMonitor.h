#pragma once

// Contador de FPS del juego/programa en primer plano, SIN inyectar nada en su
// proceso: escucha los eventos que el propio Windows ya emite por ETW (Event
// Tracing for Windows) para el proveedor DXGI (usado por Direct3D/DXGI al
// presentar cada fotograma). Es la misma familia de técnicas que usa la Barra
// de juegos de Xbox para su contador de FPS, así que no debería activar
// sistemas anti-trampas (EAC, BattlEye, etc.), a diferencia de inyectar una
// DLL para enganchar Present() directamente (lo que hacen RTSS/Fraps).
//
// Cómo identifica cuál evento es "Present" sin tener que adivinar su nombre o
// número exactos (que cambian entre versiones de Windows): de todos los tipos
// de evento que manda el proveedor DXGI para un proceso, el de "Present" es,
// por definición, el que se repite muchísimas veces por segundo (una vez por
// fotograma); el resto (crear el swapchain, cambiar su tamaño, etc.) ocurre
// solo de vez en cuando. Por eso cada medio segundo se toma el tipo de evento
// más frecuente de ese proceso en el último segundo, y esa frecuencia es el FPS.
//
// Nota de implementación: no se pudo probar con un juego real en ejecución
// (este módulo se escribió y verificó solo por sintaxis/enlace, sin un Windows
// con GPU a mano). Si el contador se queda siempre en "sin datos", usa
// GetDiagnosticsText() para ver en qué paso se traba.

#include <windows.h>

#include <string>

namespace fps {

// Arranca la sesión de rastreo en segundo plano. Seguro de llamar varias
// veces (no hace nada si ya está activa). Requiere permisos de administrador
// (el programa ya los exige siempre).
void Start();

// Detiene la sesión y libera sus recursos. Seguro de llamar aunque no esté activa.
void Stop();

// FPS del proceso en primer plano en el último segundo, o -1 si no hay datos
// recientes (p. ej. no hay ningún juego presentando fotogramas ahora mismo,
// o el rastreo no pudo iniciarse).
int GetForegroundFps();

// Línea corta de diagnóstico para mostrar en la interfaz: indica si el
// rastreo arrancó bien, cuántos eventos ha recibido en total y, si detecta
// actividad, de qué proceso. Pensada para saber, sin herramientas externas,
// en qué paso se traba si el contador nunca muestra un número.
std::wstring GetDiagnosticsText();

} // namespace fps
