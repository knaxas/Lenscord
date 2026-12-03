cmake_minimum_required(VERSION 3.24)
project(Lenscord VERSION 1.0.0 LANGUAGES CXX)

if(NOT MSVC)
    message(FATAL_ERROR "Lenscord needs MSVC (Visual Studio / Build Tools) and the Windows 11 SDK.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
add_compile_options(/W3 /utf-8 /MP)

set(LENSCORD_VERSION "1.0.0" CACHE STRING "Lenscord version (x.y.z, optional suffix)")
if(NOT LENSCORD_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "LENSCORD_VERSION must start with x.y.z, got '${LENSCORD_VERSION}'")
endif()
set(LENSCORD_VERSION_MAJOR ${CMAKE_MATCH_1})
set(LENSCORD_VERSION_MINOR ${CMAKE_MATCH_2})
set(LENSCORD_VERSION_PATCH ${CMAKE_MATCH_3})
configure_file(app/version.h.in ${CMAKE_BINARY_DIR}/generated/version.h @ONLY)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

include(FetchContent)
FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.8.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(imgui json)

add_library(LenscordVCam SHARED
    vcam/vcam.h
    vcam/dllmain.cpp
    vcam/media_source.cpp
    vcam/media_stream.cpp
    vcam/frames.cpp
    vcam/vcam.def)
target_link_libraries(LenscordVCam PRIVATE mfplat mfuuid mf advapi32 ole32)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)

add_executable(Lenscord WIN32
    app/main.cpp
    app/app.h
    app/app.cpp
    app/ui.cpp
    app/net.h
    app/net.cpp
    app/usbmux.h
    app/usbmux.cpp
    app/adb.h
    app/adb.cpp
    app/device_manager.h
    app/device_manager.cpp
    app/decoder.h
    app/decoder.cpp
    app/pipeline.h
    app/pipeline.cpp
    app/vcam_host.h
    app/vcam_host.cpp
    app/preview.h
    app/preview.cpp
    app/settings.h
    app/settings.cpp
    app/plugin_manager.h
    app/plugin_manager.cpp
    app/app.manifest
    app/app.rc)
target_include_directories(Lenscord PRIVATE app common sdk ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(Lenscord PRIVATE
    imgui nlohmann_json::nlohmann_json
    d3d11 dxgi d3dcompiler dwmapi
    mfplat mf mfuuid mfsensorgroup
    ws2_32 ole32 shell32 advapi32 user32 strmiids windowscodecs)
add_dependencies(Lenscord LenscordVCam)

FetchContent_Declare(onnxruntime
    URL https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg
    URL_HASH SHA256=57E9F11B73437BEF7A309496135D4C1F96B1A8E9DDBA60013FA27BFC1D788681
    DOWNLOAD_NAME onnxruntime-directml-1.24.4.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(directml
    URL https://api.nuget.org/v3-flatcontainer/microsoft.ai.directml/1.15.4/microsoft.ai.directml.1.15.4.nupkg
    URL_HASH SHA256=4E7CB7DDCE8CF837A7A75DC029209B520CA0101470FCDF275C1F49736A3615B9
    DOWNLOAD_NAME directml-1.15.4.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(onnxruntime directml)
set(ORT_NATIVE ${onnxruntime_SOURCE_DIR}/runtimes/win-x64/native)

set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
set(CMAKE_INSTALL_UCRT_LIBRARIES FALSE)
include(InstallRequiredSystemLibraries)

set(BACKGROUND_DIR ${CMAKE_BINARY_DIR}/bin/plugins/background)
add_library(background SHARED plugins/background/background.cpp)
target_include_directories(background PRIVATE sdk ${onnxruntime_SOURCE_DIR}/build/native/include)
target_link_libraries(background PRIVATE ${ORT_NATIVE}/onnxruntime.lib windowscodecs ole32 mfplat mfreadwrite mfuuid d3d11 dxgi)
set_target_properties(background PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${BACKGROUND_DIR})
add_custom_command(TARGET background POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BACKGROUND_DIR}/models
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/plugins/background/plugin.json ${BACKGROUND_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/plugins/background/models/selfie_segmentation.onnx
        ${CMAKE_SOURCE_DIR}/plugins/background/models/modnet.onnx
        ${CMAKE_SOURCE_DIR}/plugins/background/models/MODELS.md
        ${BACKGROUND_DIR}/models
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${ORT_NATIVE}/onnxruntime.dll ${ORT_NATIVE}/onnxruntime_providers_shared.dll
        ${directml_SOURCE_DIR}/bin/x64-win/DirectML.dll
        ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}
        ${BACKGROUND_DIR})
add_dependencies(Lenscord background)

FetchContent_Declare(qrcodegen
    URL https://github.com/nayuki/QR-Code-generator/archive/refs/tags/v1.8.0.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(qrcodegen)
target_sources(Lenscord PRIVATE ${qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp)
target_include_directories(Lenscord PRIVATE ${qrcodegen_SOURCE_DIR}/cpp)

set(WIFI_CAMERA_DIR ${CMAKE_BINARY_DIR}/bin/plugins/wifi-camera)
add_library(wifi_camera SHARED
    plugins/wifi-camera/wifi_camera.cpp
    plugins/wifi-camera/wifi_camera.rc
    ${qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp)
target_include_directories(wifi_camera PRIVATE sdk ${qrcodegen_SOURCE_DIR}/cpp)
target_link_libraries(wifi_camera PRIVATE ws2_32 secur32 crypt32 ncrypt bcrypt iphlpapi windowscodecs ole32 gdi32)
set_target_properties(wifi_camera PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${WIFI_CAMERA_DIR})
add_custom_command(TARGET wifi_camera POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/plugins/wifi-camera/plugin.json ${WIFI_CAMERA_DIR})
add_dependencies(Lenscord wifi_camera)

add_executable(LenscordFakeDevice tools/fake_device.cpp)
target_link_libraries(LenscordFakeDevice PRIVATE mfplat mfuuid ws2_32 ole32)
