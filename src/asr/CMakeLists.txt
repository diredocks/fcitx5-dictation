add_library(dictation_asr STATIC
    asr_provider.cpp
    curl_session.cpp
    doubao/identity.cpp
    doubao/codec.cpp
    doubao/provider.cpp
    agy_cli_provider.cpp
)

target_link_libraries(dictation_asr
    PUBLIC
        dictation_common
    PRIVATE
        CURL::libcurl
        OpenSSL::Crypto
        ZLIB::ZLIB
        PkgConfig::OPUS
        nlohmann_json::nlohmann_json
)
