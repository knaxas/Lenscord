cmake_minimum_required(VERSION 3.20)
project(lenscord_grayscale_plugin CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

add_library(grayscale SHARED grayscale.cpp)
target_include_directories(grayscale PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
set_target_properties(grayscale PROPERTIES PREFIX "")

set(PACKAGE_DIR ${CMAKE_BINARY_DIR}/grayscale)
add_custom_command(TARGET grayscale POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${PACKAGE_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:grayscale> ${CMAKE_CURRENT_SOURCE_DIR}/plugin.json ${PACKAGE_DIR}
    COMMAND ${CMAKE_COMMAND} -E chdir ${PACKAGE_DIR} ${CMAKE_COMMAND} -E tar cf ${CMAKE_BINARY_DIR}/grayscale.zip --format=zip -- grayscale.dll plugin.json)
