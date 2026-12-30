add_executable(test_common_audio
    test_common_audio.cpp
)
target_link_libraries(test_common_audio PRIVATE
    voice_common
    voice_audio
    voice_asr
    voice_compile_warnings
)
add_test(NAME test_common_audio COMMAND test_common_audio)

add_executable(test_addon
    test_addon.cpp
)
target_link_libraries(test_addon PRIVATE
    voice_addon
    voice_compile_warnings
)
add_test(NAME test_addon COMMAND test_addon)
