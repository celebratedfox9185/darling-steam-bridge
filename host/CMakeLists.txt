# Native Linux helper.  This file is used both by the standalone build and
# when the repository is a submodule of Darling.

add_executable(darling-steam-bridge
    src/main.cpp
    ../darling/src/wire.cpp
)

target_compile_options(darling-steam-bridge PRIVATE -std=c++17)

target_include_directories(darling-steam-bridge PRIVATE
    ../darling/include
)

target_link_libraries(darling-steam-bridge PRIVATE
    ${CMAKE_DL_LIBS}
    pthread
)

install(TARGETS darling-steam-bridge DESTINATION bin)
