add_library(dictation_common STATIC
    capsule_protocol.cpp
)

target_include_directories(dictation_common PUBLIC
    ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(dictation_common PUBLIC
    dictation_compile_warnings
    Threads::Threads
)
