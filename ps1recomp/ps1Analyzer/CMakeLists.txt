# ps1Analyzer -- reduced to the ELF parser the runtime uses to load PS-X ELF
# files (main_host.cpp). The analyzer proper was archived at tag
# archive/recompiler-2026-12-08.
add_library(ps1Analyzer_lib
    src/elf_parser.cpp
)

target_include_directories(ps1Analyzer_lib
    PUBLIC include
    PRIVATE src
)

target_link_libraries(ps1Analyzer_lib
    PUBLIC
        elfio
        fmt::fmt
)
