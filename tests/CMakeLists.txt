find_package(Catch2 3 REQUIRED)
include(Catch)

add_library(dictation_test_support INTERFACE)
target_include_directories(dictation_test_support INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(dictation_test_support INTERFACE
    dictation_compile_warnings
    Catch2::Catch2WithMain
)

function(dictation_add_test_suite)
    cmake_parse_arguments(ARG "" "NAME;PREFIX" "SOURCES;LIBS" ${ARGN})
    add_executable(${ARG_NAME} ${ARG_SOURCES})
    target_link_libraries(${ARG_NAME} PRIVATE
        dictation_test_support
        ${ARG_LIBS}
    )
    catch_discover_tests(${ARG_NAME}
        TEST_PREFIX "${ARG_PREFIX}."
    )
endfunction()

dictation_add_test_suite(
    NAME test_common
    PREFIX common
    SOURCES
        common/test_fd.cpp
        common/test_file_utils.cpp
        common/test_utf8_utils.cpp
        common/test_capsule_protocol.cpp
        common/test_async_worker.cpp
        common/test_ring_buffer.cpp
    LIBS
        dictation_common
)

dictation_add_test_suite(
    NAME test_audio
    PREFIX audio
    SOURCES
        audio/test_rms.cpp
        audio/test_pulse_capture.cpp
    LIBS
        dictation_audio
)

dictation_add_test_suite(
    NAME test_processor
    PREFIX processor
    SOURCES
        processor/test_text_processor.cpp
        processor/test_spacing.cpp
    LIBS
        dictation_processor
)

dictation_add_test_suite(
    NAME test_asr
    PREFIX asr
    SOURCES
        asr/test_asr_provider.cpp
        asr/test_shared_utils.cpp
        asr/doubao/test_codec.cpp
        asr/doubao/test_identity.cpp
        asr/doubao/test_provider.cpp
        asr/wetype/test_provider.cpp
        asr/qwen/test_provider.cpp
        asr/baidu/test_provider.cpp
        asr/sogou/test_provider.cpp
        asr/ifly/test_provider.cpp
        asr/chatterfly/test_provider.cpp
        asr/agy/test_provider.cpp
    LIBS
        dictation_asr
        OpenSSL::Crypto
        ZLIB::ZLIB
        nlohmann_json::nlohmann_json
)

dictation_add_test_suite(
    NAME test_addon
    PREFIX addon
    SOURCES
        addon/test_env_listener.cpp
        addon/test_config.cpp
        addon/test_hotkey_tracker.cpp
        addon/test_addon.cpp
    LIBS
        dictation_addon
)
