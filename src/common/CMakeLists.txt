add_library(dictation_common STATIC
    async_worker.cpp
    ring_buffer.cpp
    capsule_protocol.cpp
    file_utils.cpp
    utf8_utils.cpp
)

target_link_libraries(dictation_common PUBLIC
    dictation_compile_warnings
    Threads::Threads
)
