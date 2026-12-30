add_library(voice_audio STATIC
    rms.cpp
    pulse_capture.cpp
)

target_link_libraries(voice_audio
    PUBLIC
        voice_common
    PRIVATE
        PkgConfig::PULSE_SIMPLE
)
