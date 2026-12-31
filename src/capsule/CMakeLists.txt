find_package(Qt6 REQUIRED COMPONENTS Widgets)
find_package(LayerShellQt REQUIRED)

add_executable(fcitx5-dictation-capsule
    main.cpp
    ${PROJECT_SOURCE_DIR}/src/sdk/utf8_utils.cpp
)

target_link_libraries(fcitx5-dictation-capsule PRIVATE
    dictation_common
    dictation_compile_warnings
    Qt6::Widgets
    LayerShellQt::Interface
)

install(TARGETS fcitx5-dictation-capsule
    DESTINATION "${FCITX_INSTALL_LIBEXECDIR}"
)
