cmake_minimum_required(VERSION 3.22)
project(fcitx5-dictation VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CTest)

option(BUILD_CAPSULE "Build Qt6 bottom capsule helper" ON)

find_package(Fcitx5Core 5.1.12 REQUIRED)
find_package(Fcitx5Config REQUIRED)
find_package(Fcitx5Utils REQUIRED)
find_package(Threads REQUIRED)
find_package(CURL 7.86 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(PkgConfig REQUIRED)

pkg_check_modules(PULSE_SIMPLE REQUIRED IMPORTED_TARGET libpulse-simple)
pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)

# Core object library: MUST NOT link Qt, Wayland, or Cairo.
add_library(fcitx5_voice_core OBJECT
    src/core/addon.cpp
    src/core/pulse_capture.cpp
    src/core/doubao_ime_provider.cpp
    src/core/agy_cli_provider.cpp
    src/core/capsule_proxy.cpp
)

set_target_properties(fcitx5_voice_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

target_compile_options(fcitx5_voice_core PRIVATE
    -Wall -Wextra -Wpedantic
)

target_compile_definitions(fcitx5_voice_core PUBLIC
    FCITX5_VOICE_CAPSULE_PATH="${FCITX_INSTALL_LIBEXECDIR}/fcitx5-voice-capsule"
)

target_include_directories(fcitx5_voice_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(fcitx5_voice_core PUBLIC
    Fcitx5::Core
    Fcitx5::Config
    Fcitx5::Utils
    PkgConfig::PULSE_SIMPLE
    PkgConfig::OPUS
    CURL::libcurl
    OpenSSL::Crypto
    ZLIB::ZLIB
    nlohmann_json::nlohmann_json
    Threads::Threads
)

add_library(fcitx5-voice MODULE)
target_link_libraries(fcitx5-voice PRIVATE fcitx5_voice_core)
set_target_properties(fcitx5-voice PROPERTIES
    OUTPUT_NAME "fcitx5-voice"
)

install(TARGETS fcitx5-voice
    DESTINATION "${FCITX_INSTALL_ADDONDIR}"
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/voice.conf.in"
    "${CMAKE_CURRENT_BINARY_DIR}/voice.conf"
    @ONLY
)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/voice.conf"
    DESTINATION "${FCITX_INSTALL_PKGDATADIR}/addon"
)

if (BUILD_CAPSULE)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
    find_package(LayerShellQt REQUIRED)

    add_executable(fcitx5-voice-capsule
        src/capsule/main.cpp
    )
    target_compile_options(fcitx5-voice-capsule PRIVATE
        -Wall -Wextra -Wpedantic
    )
    target_link_libraries(fcitx5-voice-capsule PRIVATE
        Qt6::Widgets
        LayerShellQt::Interface
    )
    install(TARGETS fcitx5-voice-capsule
        DESTINATION "${FCITX_INSTALL_LIBEXECDIR}"
    )
endif ()

if (BUILD_TESTING)
    add_executable(test_step1
        tests/test_step1.cpp
    )
    target_compile_options(test_step1 PRIVATE
        -Wall -Wextra -Wpedantic
    )
    target_link_libraries(test_step1 PRIVATE
        fcitx5_voice_core
    )
    add_test(NAME test_step1 COMMAND test_step1)
endif ()
