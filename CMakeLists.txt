cmake_minimum_required(VERSION 3.25)
project(stone LANGUAGES CXX)

option(STONE_SANITIZE "AddressSanitizer, plus UndefinedBehaviorSanitizer where the compiler has it" OFF)
set(STONE_FUZZ_ITERATIONS 1000000 CACHE STRING "Inputs the fuzz test runs")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(stone_flags INTERFACE)
if(MSVC)
    # CMake's defaults turn exceptions and RTTI on; drop them so /EHs-c- /GR- do not override.
    string(REGEX REPLACE "/EH[a-z]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REPLACE "/GR" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(stone_flags INTERFACE /EHs-c- /GR- /W4 /WX /permissive- /utf-8)
    target_compile_definitions(stone_flags INTERFACE _HAS_EXCEPTIONS=0 _CRT_SECURE_NO_WARNINGS)
    if(STONE_SANITIZE)
        target_compile_options(stone_flags INTERFACE /fsanitize=address)
    endif()
else()
    target_compile_options(stone_flags INTERFACE -fno-exceptions -fno-rtti -Wall -Wextra -Wpedantic -Wshadow -Werror)
    if(STONE_SANITIZE)
        set(stone_sanitizers -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=all -fno-omit-frame-pointer)
        target_compile_options(stone_flags INTERFACE ${stone_sanitizers})
        target_link_options(stone_flags INTERFACE ${stone_sanitizers})
    endif()
endif()

# MSVC's ASan runtime is a DLL next to cl.exe; copy it so executables also run outside a developer prompt.
function(stone_copy_asan_runtime target)
    if(MSVC AND STONE_SANITIZE)
        get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${compiler_dir}/clang_rt.asan_dynamic-x86_64.dll" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()

add_library(stone_compiler STATIC
    src/json.cpp
    src/lexer.cpp
    src/parser.cpp
    src/diagnostics.cpp
    src/format.cpp
    src/cards.cpp
    src/slots.cpp
    src/edits.cpp
    src/check/types.cpp
    src/check/declare.cpp
    src/check/body.cpp
    src/check/flow.cpp
    src/check/check.cpp)
target_include_directories(stone_compiler PUBLIC include)
target_link_libraries(stone_compiler PRIVATE stone_flags)

add_executable(stonec tools/stonec/main.cpp)
target_link_libraries(stonec PRIVATE stone_compiler stone_flags)
stone_copy_asan_runtime(stonec)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
