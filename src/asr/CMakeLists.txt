add_library(dictation_asr STATIC
    asr_provider.cpp
    audio_utils.cpp
    crypto_utils.cpp
    curl_session.cpp
    opus_encoder.cpp
    protobuf_utils.cpp
    doubao/identity.cpp
    doubao/codec.cpp
    doubao/provider.cpp
    agy/provider.cpp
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
        protozero::protozero
)
