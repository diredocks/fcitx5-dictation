add_library(dictation_common STATIC
    capsule_protocol.cpp
    utf8_utils.cpp
)

target_link_libraries(dictation_common PUBLIC
    dictation_compile_warnings
    Threads::Threads
)
