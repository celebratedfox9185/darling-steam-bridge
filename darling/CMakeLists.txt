project(libSteamApi)

include(darling_lib)

set(DYLIB_INSTALL_NAME "/usr/lib/libsteam_api.dylib")
set(DYLIB_COMPAT_VERSION "1.0.0")
set(DYLIB_CURRENT_VERSION "1.0.0")

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

add_darling_library(steam_api SHARED
    src/wire.cpp
    src/steam_api.cpp
    src/steam_api_flat.cpp
    src/trampolines.cpp
)

target_compile_options(steam_api PRIVATE -std=c++17)

target_link_libraries(steam_api system cxx)

set_property(TARGET steam_api APPEND_STRING PROPERTY
    LINK_FLAGS " -Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/steam_api.exp")

make_fat(steam_api)

install(TARGETS steam_api DESTINATION libexec/darling/usr/lib)
install(FILES include/DarlingSteam/wire.h DESTINATION include/DarlingSteam)
