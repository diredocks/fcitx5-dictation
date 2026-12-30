add_library(voice_addon STATIC
    hotkey_tracker.cpp
    capsule_proxy.cpp
    addon.cpp
)

target_compile_definitions(voice_addon PUBLIC
    FCITX5_VOICE_CAPSULE_PATH="${FCITX_INSTALL_LIBEXECDIR}/fcitx5-voice-capsule"
    FCITX_GETTEXT_DOMAIN="fcitx5-voice"
    VOICE_LOCALEDIR="${FCITX_INSTALL_LOCALEDIR}"
)

target_link_libraries(voice_addon PUBLIC
    voice_common
    voice_audio
    voice_asr
    Fcitx5::Core
    Fcitx5::Config
    Fcitx5::Utils
)

# Keep factory.cpp directly on the MODULE target so static archive
# dead-stripping never drops fcitx_addon_factory_instance*.
add_library(fcitx5-voice MODULE
    factory.cpp
)

target_link_libraries(fcitx5-voice PRIVATE
    voice_addon
    voice_compile_warnings
)

set_target_properties(fcitx5-voice PROPERTIES
    OUTPUT_NAME "fcitx5-voice"
)

install(TARGETS fcitx5-voice
    DESTINATION "${FCITX_INSTALL_ADDONDIR}"
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/voice.conf.in"
    "${CMAKE_CURRENT_BINARY_DIR}/voice.conf"
    @ONLY
)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/voice.conf"
    DESTINATION "${FCITX_INSTALL_PKGDATADIR}/addon"
)
