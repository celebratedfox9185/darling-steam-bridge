cmake_minimum_required(VERSION 3.16)

project(darling-steam-bridge LANGUAGES CXX)

enable_testing()

# Standalone build: the native helper and its host-side tests.  The guest
# dylib is built by darling/CMakeLists.txt when this repository is included
# from the Darling source tree.
add_subdirectory(host)
add_subdirectory(tests)
