add_executable(test_common_audio
    test_common_audio.cpp
)
target_link_libraries(test_common_audio PRIVATE
    dictation_common
    dictation_audio
    dictation_asr
    dictation_processor
    dictation_compile_warnings
)
add_test(NAME test_common_audio COMMAND test_common_audio)

add_executable(test_addon
    test_addon.cpp
)
target_link_libraries(test_addon PRIVATE
    dictation_addon
    dictation_compile_warnings
)
add_test(NAME test_addon COMMAND test_addon)

add_executable(test_doubao_ime
    test_doubao_ime.cpp
)
target_link_libraries(test_doubao_ime PRIVATE
    dictation_asr
    dictation_common
    dictation_compile_warnings
    OpenSSL::Crypto
    ZLIB::ZLIB
    nlohmann_json::nlohmann_json
)
add_test(NAME test_doubao_ime COMMAND test_doubao_ime)
