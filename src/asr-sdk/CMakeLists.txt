include(CMakePackageConfigHelpers)

add_library(dictation_asr_sdk SHARED
    async_worker.cpp
    ring_buffer.cpp
    asr_provider.cpp
    asr_addon.cpp
)
add_library(Fcitx5Dictation::AsrSDK ALIAS dictation_asr_sdk)

set_target_properties(dictation_asr_sdk PROPERTIES
    OUTPUT_NAME "fcitx5-dictation-asr-sdk"
    EXPORT_NAME "AsrSDK"
    VERSION "${PROJECT_VERSION}"
    SOVERSION "${PROJECT_VERSION_MAJOR}"
    INSTALL_RPATH "$ORIGIN;${FCITX_INSTALL_LIBDIR}"
)

target_include_directories(dictation_asr_sdk
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${FCITX_INSTALL_INCLUDEDIR}>
)

target_link_libraries(dictation_asr_sdk
    PUBLIC
        Fcitx5::Core
        Fcitx5::Config
        Fcitx5::Utils
        Threads::Threads
    PRIVATE
        $<BUILD_INTERFACE:dictation_compile_warnings>
)

install(TARGETS dictation_asr_sdk
    EXPORT Fcitx5DictationTargets
    LIBRARY DESTINATION "${FCITX_INSTALL_LIBDIR}"
)

install(DIRECTORY "${PROJECT_SOURCE_DIR}/include/fcitx5-dictation"
    DESTINATION "${FCITX_INSTALL_INCLUDEDIR}"
)

install(EXPORT Fcitx5DictationTargets
    FILE Fcitx5DictationTargets.cmake
    NAMESPACE Fcitx5Dictation::
    DESTINATION "${FCITX_INSTALL_LIBDIR}/cmake/Fcitx5Dictation"
)

configure_package_config_file(
    "${PROJECT_SOURCE_DIR}/cmake/Fcitx5DictationConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/Fcitx5DictationConfig.cmake"
    INSTALL_DESTINATION "${FCITX_INSTALL_LIBDIR}/cmake/Fcitx5Dictation"
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/Fcitx5DictationConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/Fcitx5DictationConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/Fcitx5DictationConfigVersion.cmake"
    DESTINATION "${FCITX_INSTALL_LIBDIR}/cmake/Fcitx5Dictation"
)
