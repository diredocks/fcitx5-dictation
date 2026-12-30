add_library(voice_common STATIC
    async_worker.cpp
    ring_buffer.cpp
    capsule_protocol.cpp
    file_utils.cpp
    utf8_utils.cpp
)

target_link_libraries(voice_common PUBLIC
    voice_compile_warnings
    Threads::Threads
)
