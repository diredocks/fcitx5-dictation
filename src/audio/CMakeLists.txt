add_library(dictation_audio STATIC
    rms.cpp
    pulse_capture.cpp
)

target_link_libraries(dictation_audio
    PUBLIC
        dictation_common
    PRIVATE
        PkgConfig::PULSE_SIMPLE
)
