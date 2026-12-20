# Shared support routines used by both middle-end and backend analyses.
add_library(sysy_utils OBJECT dominance_analyzer.cpp dynamic_bitset.cpp)
target_link_libraries(sysy_utils PRIVATE sysy_options)
