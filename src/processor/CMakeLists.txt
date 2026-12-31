add_library(dictation_processor STATIC
    text_processor.cpp
    punctuation.cpp
    spacing.cpp
)

target_link_libraries(dictation_processor PUBLIC
    dictation_common
)
