cmake_minimum_required(VERSION 3.24)
project(Lazo VERSION 0.7.5 LANGUAGES CXX RC)

add_executable(Lazo WIN32
    src/main.cpp
    src/App.cpp
    src/Clipboard.cpp
    src/Config.cpp
    src/FileTransfer.cpp
    src/Input.cpp
    src/Network.cpp
    src/Protocol.cpp
    src/RemoteInput.cpp
    src/UdpMouse.cpp
    src/lazo.rc
)

target_compile_features(Lazo PRIVATE cxx_std_17)
target_compile_definitions(Lazo PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_include_directories(Lazo PRIVATE src)
target_link_libraries(Lazo PRIVATE bcrypt comctl32 gdi32 iphlpapi ole32 shell32 user32 ws2_32)

if(MSVC)
    target_compile_options(Lazo PRIVATE /W4 /permissive- /EHsc /utf-8)
    target_link_options(Lazo PRIVATE /MANIFEST:NO)
endif()

set_target_properties(Lazo PROPERTIES
    OUTPUT_NAME "Lazo-${PROJECT_VERSION}"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

option(LAZO_BUILD_TESTS "Compilar las pruebas locales de Lazo" OFF)
if(LAZO_BUILD_TESTS)
    enable_testing()
    add_executable(LazoNetworkTest tests/NetworkTest.cpp)
    add_executable(LazoInputTest tests/InputTest.cpp src/Input.cpp)
    add_executable(LazoRemoteInputTest tests/RemoteInputTest.cpp src/Input.cpp src/RemoteInput.cpp)
    add_executable(LazoFileTransferTest tests/FileTransferTest.cpp src/FileTransfer.cpp)
    target_link_libraries(LazoFileTransferTest PRIVATE ole32 shell32)
    foreach(target LazoNetworkTest LazoInputTest LazoRemoteInputTest LazoFileTransferTest)
        target_sources(${target} PRIVATE src/Network.cpp src/Protocol.cpp src/UdpMouse.cpp)
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
        target_include_directories(${target} PRIVATE src)
        target_link_libraries(${target} PRIVATE bcrypt iphlpapi user32 ws2_32)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES TIMEOUT 15)
    endforeach()
    set_tests_properties(LazoRemoteInputTest LazoFileTransferTest PROPERTIES TIMEOUT 25)
    add_test(NAME LazoNetworkIPv6 COMMAND LazoNetworkTest --ipv6)
    add_test(NAME LazoUdpMouse COMMAND LazoNetworkTest --udp)
    add_test(NAME LazoUdpSender COMMAND LazoNetworkTest --sender)
    set_tests_properties(LazoUdpSender PROPERTIES TIMEOUT 25)
    set_tests_properties(LazoNetworkIPv6 LazoUdpMouse PROPERTIES TIMEOUT 15)
endif()
