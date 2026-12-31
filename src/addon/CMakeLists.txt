add_library(dictation_addon STATIC
    hotkey_tracker.cpp
    capsule_proxy.cpp
    provider_host.cpp
    addon.cpp
)

target_compile_definitions(dictation_addon PUBLIC
    FCITX5_DICTATION_CAPSULE_PATH="${FCITX_INSTALL_LIBEXECDIR}/fcitx5-dictation-capsule"
    FCITX_GETTEXT_DOMAIN="fcitx5-dictation"
    DICTATION_LOCALEDIR="${FCITX_INSTALL_LOCALEDIR}"
)

target_link_libraries(dictation_addon PUBLIC
    dictation_common
    dictation_audio
    Fcitx5Dictation::AsrSDK
    dictation_processor
    Fcitx5::Core
    Fcitx5::Config
    Fcitx5::Utils
    Fcitx5::Module::Notifications
)

# Keep factory.cpp directly on the MODULE target so static archive
# dead-stripping never drops fcitx_addon_factory_instance*.
add_library(fcitx5-dictation MODULE
    factory.cpp
)

target_link_libraries(fcitx5-dictation PRIVATE
    dictation_addon
    dictation_compile_warnings
)

set_target_properties(fcitx5-dictation PROPERTIES
    OUTPUT_NAME "fcitx5-dictation"
    INSTALL_RPATH "$ORIGIN/..;${FCITX_INSTALL_LIBDIR}"
)

install(TARGETS fcitx5-dictation
    DESTINATION "${FCITX_INSTALL_ADDONDIR}"
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/dictation.conf.in"
    "${CMAKE_CURRENT_BINARY_DIR}/dictation.conf"
    @ONLY
)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/dictation.conf"
    DESTINATION "${FCITX_INSTALL_PKGDATADIR}/addon"
)
