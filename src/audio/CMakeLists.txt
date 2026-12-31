add_library(dictation_audio STATIC
    rms.cpp
    pulse_capture.cpp
)

target_link_libraries(dictation_audio
    PUBLIC
        Fcitx5Dictation::SDK
        dictation_compile_warnings
    PRIVATE
        PkgConfig::PULSE_SIMPLE
)
