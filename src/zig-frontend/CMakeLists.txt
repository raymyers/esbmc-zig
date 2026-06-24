# `mangle` is defined in scripts/cmake/Utils.cmake. Flail the vendored Zig
# dumper (dumper/dump_ast.zig) into a C source so it is embedded in the binary
# and written to a temp dir at parse time -- same mechanism the Python frontend
# uses for its parser.
mangle(${CMAKE_CURRENT_BINARY_DIR}/zigastgen.c
       ${CMAKE_CURRENT_SOURCE_DIR} # input directory holding the .zig dumper
       RECURSIVE 1
       WILDCARD *.zig
       SINGLE
       PREFIX esbmc_zigastgen_
       MACRO ESBMC_FLAIL
       ACC_HEADERS_INTO ${CMAKE_CURRENT_BINARY_DIR}/zigastgen.h
       LIST_DIRECTORIES FALSE
)

add_library(zigfrontend STATIC
            zig_language.cpp
            zig_converter.cpp
            zigastgen.c)

target_include_directories(zigfrontend
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${CMAKE_BINARY_DIR}/src/zig-frontend
    PUBLIC ${CMAKE_SOURCE_DIR}/src
    PUBLIC ${Boost_INCLUDE_DIRS}
)

target_link_libraries(zigfrontend PUBLIC nlohmann_json::nlohmann_json PRIVATE fmt::fmt bigint)
