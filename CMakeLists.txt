cmake_minimum_required(VERSION 3.20)
project(SystemOfPerformance LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(SystemOfPerformance WIN32
    src/main.cpp
    src/MainWindow.cpp
    src/MainWindow.h
    src/SystemOptimizer.cpp
    src/SystemOptimizer.h
    src/FpsMonitor.cpp
    src/FpsMonitor.h
    resources/resource.rc
    resources/app.manifest
)

target_compile_definitions(SystemOfPerformance PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

if(MSVC)
    target_compile_options(SystemOfPerformance PRIVATE /W4 /EHsc /utf-8)
endif()

target_link_libraries(SystemOfPerformance PRIVATE
    user32
    gdi32
    shell32
    ole32
    windowscodecs
    dwmapi
    d2d1
    dwrite
    advapi32
    psapi
    secur32
    uxtheme
    shcore
    taskschd
    oleaut32
)
