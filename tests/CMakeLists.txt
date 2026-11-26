enable_testing()

find_package(Python3 COMPONENTS Interpreter)
if (Python3_Interpreter_FOUND)
    add_test(NAME steam_exports
        COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/check_exports.py)
    add_test(NAME steam_trampolines
        COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/../darling/tools/gen_trampolines.py --check)
    add_test(NAME steam_slots
        COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/check_slots.py)
endif()

add_executable(steam_wire_test
    src/steam_wire.cpp
    ../darling/src/wire.cpp
)
target_compile_options(steam_wire_test PRIVATE -std=c++17)
target_include_directories(steam_wire_test PRIVATE ../darling/include)
add_test(NAME steam_wire COMMAND steam_wire_test)

add_executable(steam_callback_layout_test src/steam_callback_layout.cpp
    ../darling/src/wire.cpp)
target_compile_options(steam_callback_layout_test PRIVATE -std=c++17)
target_include_directories(steam_callback_layout_test PRIVATE ../darling/include)
add_test(NAME steam_callback_layout COMMAND steam_callback_layout_test)

add_library(steamclient_test SHARED src/steamclient_test.cpp)
target_compile_options(steamclient_test PRIVATE -std=c++17 -fPIC)
target_include_directories(steamclient_test PRIVATE ../darling/include)

# Older host libraries do not export Steam_IsKnownInterface.  A second mock
# pins the bridge's behavior in that case.
add_library(steamclient_no_versions_test SHARED src/steamclient_test.cpp)
target_compile_options(steamclient_no_versions_test PRIVATE -std=c++17 -fPIC)
target_compile_definitions(steamclient_no_versions_test PRIVATE DARLING_TEST_NO_IS_KNOWN_INTERFACE=1)
target_include_directories(steamclient_no_versions_test PRIVATE ../darling/include)

add_executable(steam_bridge_test
    src/steam_bridge.cpp
    ../darling/src/wire.cpp
)
target_compile_options(steam_bridge_test PRIVATE -std=c++17)
target_include_directories(steam_bridge_test PRIVATE ../darling/include)
target_link_libraries(steam_bridge_test PRIVATE pthread)
add_test(NAME steam_bridge COMMAND steam_bridge_test
    $<TARGET_FILE:darling-steam-bridge> $<TARGET_FILE:steamclient_test>
    $<TARGET_FILE:steamclient_no_versions_test>)
