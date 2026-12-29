cmake_minimum_required(VERSION 3.24)
project(Lazo VERSION 0.7.0 LANGUAGES CXX RC)

add_executable(Lazo WIN32
    src/main.cpp
    src/App.cpp
    src/Clipboard.cpp
    src/Config.cpp
    src/FileTransfer.cpp
    src/Input.cpp
    src/Network.cpp
    src/Protocol.cpp
    src/lazo.rc
)

target_compile_features(Lazo PRIVATE cxx_std_17)
target_compile_definitions(Lazo PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_include_directories(Lazo PRIVATE src)
target_link_libraries(Lazo PRIVATE comctl32 gdi32 ole32 shell32 user32 ws2_32)

if(MSVC)
    target_compile_options(Lazo PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_options(Lazo PRIVATE /MANIFEST:NO)
endif()

set_target_properties(Lazo PROPERTIES
    OUTPUT_NAME "Lazo-${PROJECT_VERSION}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)
