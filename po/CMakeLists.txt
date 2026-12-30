set(VOICE_PO_LANGUAGES zh_CN)

foreach (lang IN LISTS VOICE_PO_LANGUAGES)
    set(mo_file "${CMAKE_CURRENT_BINARY_DIR}/${lang}/fcitx5-dictation.mo")
    add_custom_command(
        OUTPUT "${mo_file}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/${lang}"
        COMMAND ${GETTEXT_MSGFMT_EXECUTABLE} --check -o "${mo_file}"
                "${CMAKE_CURRENT_SOURCE_DIR}/${lang}.po"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${lang}.po"
        VERBATIM
    )
    list(APPEND VOICE_MO_FILES "${mo_file}")
    install(FILES "${mo_file}"
        DESTINATION "${FCITX_INSTALL_LOCALEDIR}/${lang}/LC_MESSAGES"
    )
endforeach ()

add_custom_target(voice_translations ALL DEPENDS ${VOICE_MO_FILES})
