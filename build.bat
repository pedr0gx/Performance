@echo off
setlocal

set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if exist "%VCVARS%" (
    call "%VCVARS%" >nul
) else (
    where cl >nul 2>&1
    if errorlevel 1 (
        echo [ERROR] No se encontro cl.exe ni vcvars64.bat de Visual Studio 2022.
        exit /b 1
    )
)

if not exist build mkdir build

set "LOG=%~dp0build\build_log.txt"
echo Compilando recursos...
rc /nologo /fo build\resource.res resources\resource.rc > "%LOG%" 2>&1
if errorlevel 1 goto :fail

echo Compilando SystemOfPerformance.exe...
cl /nologo /std:c++20 /O2 /W4 /EHsc /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
    /Fo:build\ /Fe:build\SystemOfPerformance.exe ^
    src\main.cpp src\MainWindow.cpp src\SystemOptimizer.cpp src\FpsMonitor.cpp build\resource.res ^
    /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTUAC:NO /MANIFESTINPUT:resources\app.manifest ^
    user32.lib gdi32.lib shell32.lib ole32.lib windowscodecs.lib dwmapi.lib d2d1.lib dwrite.lib advapi32.lib psapi.lib secur32.lib uxtheme.lib shcore.lib taskschd.lib oleaut32.lib >> "%LOG%" 2>&1
set "BUILD_RC=%errorlevel%"
type "%LOG%"
if not "%BUILD_RC%"=="0" goto :fail

if not exist "%~dp0build\SystemOfPerformance.exe" (
    echo.
    echo [ERROR] La compilacion termino pero el exe no existe. Probablemente el antivirus lo puso en cuarentena.
    echo         Revisa Seguridad de Windows - Historial de proteccion.
    goto :fail
)

echo.
echo [OK] Compilado exitosamente: %~dp0build\SystemOfPerformance.exe
echo Log: %LOG%
pause
endlocal
exit /b 0

:fail
echo.
if exist "%LOG%" type "%LOG%"
echo [ERROR] Fallo la compilacion. Log guardado en: %LOG%
pause
endlocal
exit /b 1
