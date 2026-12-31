cmake_minimum_required(VERSION 3.22)
project(fcitx5-dictation VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CTest)

option(BUILD_CAPSULE "Build Qt6 bottom capsule helper" ON)

add_library(dictation_compile_warnings INTERFACE)
target_compile_options(dictation_compile_warnings INTERFACE
    -Wall -Wextra -Wpedantic
    -Wshadow -Wnon-virtual-dtor -Wold-style-cast -Woverloaded-virtual
    -Wdouble-promotion
)
target_include_directories(dictation_compile_warnings INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

find_package(Threads REQUIRED)
find_package(Fcitx5Core 5.1.12 REQUIRED)
find_package(Fcitx5Config REQUIRED)
find_package(Fcitx5Utils REQUIRED)
find_package(Fcitx5ModuleNotifications REQUIRED)
find_package(CURL 7.86 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(Gettext REQUIRED)

find_path(PROTOZERO_INCLUDE_DIR NAMES protozero/pbf_reader.hpp REQUIRED)
add_library(protozero::protozero INTERFACE IMPORTED)
set_target_properties(protozero::protozero PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${PROTOZERO_INCLUDE_DIR}"
)

pkg_check_modules(PULSE_SIMPLE REQUIRED IMPORTED_TARGET libpulse-simple)
pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)

add_subdirectory(src/common)
add_subdirectory(src/audio)
add_subdirectory(src/asr)
add_subdirectory(src/processor)
add_subdirectory(src/addon)
add_subdirectory(po)

if (BUILD_CAPSULE)
    add_subdirectory(src/capsule)
endif ()

if (BUILD_TESTING)
    add_subdirectory(tests)
endif ()
