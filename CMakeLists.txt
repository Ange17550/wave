cmake_minimum_required(VERSION 3.20)
project(wave LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(wave WIN32
    src/main.cpp
    src/network.cpp
    src/screen_capture.cpp
    src/image_codec.cpp
    src/input_inject.cpp
    src/virtual_desktop.cpp
    src/host_session.cpp
    src/client_window.cpp
    src/launcher_gui.cpp
    src/clipboard.cpp
    src/audio_stream.cpp
    src/config.cpp
    src/crypto.cpp
    src/gamepad.cpp
    src/h264_codec.cpp
    src/wave.rc
    third_party/ViGEmClient-master/src/ViGEmClient.cpp
)

target_include_directories(wave PRIVATE
    third_party/ViGEmClient-master/include
)

target_compile_definitions(wave PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    target_compile_options(wave PRIVATE /W4 /EHsc /utf-8)
endif()

target_link_libraries(wave PRIVATE
    ws2_32
    iphlpapi
    d3d11
    dxgi
    d2d1
    dwrite
    windowscodecs
    ole32
    shlwapi
    dwmapi
    comctl32
    user32
    gdi32
    bcrypt
    mfplat
    mfuuid
    mf
    shell32
    setupapi
)
