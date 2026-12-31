add_executable(stone_tests
    main.cpp
    generator.cpp
    test_tree.cpp
    test_diagnostics.cpp
    test_format.cpp
    test_cards.cpp
    test_memory.cpp
    test_checker.cpp
    test_reject.cpp)
target_link_libraries(stone_tests PRIVATE stone_compiler stone_flags)
target_compile_definitions(stone_tests PRIVATE STONE_SOURCE_DIR="${PROJECT_SOURCE_DIR}" STONE_SANITIZED=$<BOOL:${STONE_SANITIZE}>)

stone_copy_asan_runtime(stone_tests)

foreach(suite tree diagnostics format cards memory checker reject)
    add_test(NAME ${suite} COMMAND stone_tests ${suite}.)
endforeach()

add_executable(stone_fuzz fuzz.cpp generator.cpp)
target_link_libraries(stone_fuzz PRIVATE stone_compiler stone_flags)
target_compile_definitions(stone_fuzz PRIVATE STONE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
stone_copy_asan_runtime(stone_fuzz)
add_test(NAME fuzz COMMAND stone_fuzz --iterations ${STONE_FUZZ_ITERATIONS})
set_tests_properties(fuzz PROPERTIES TIMEOUT 3600 LABELS fuzz)

# Test-only tools: Python for the CLI test, tiktoken (through uv) for the token budget.
find_program(STONE_UV uv)
if(STONE_UV)
    set(stone_python ${STONE_UV} run --no-project python)
    add_test(NAME token_budget
        COMMAND ${STONE_UV} run --no-project --with tiktoken==0.14.0 python
                ${CMAKE_CURRENT_SOURCE_DIR}/token_count.py ${PROJECT_SOURCE_DIR}/stone-spec-v1.0.md)
else()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(stone_python ${Python3_EXECUTABLE})
    message(WARNING "uv not found: the token budget test is not registered in this build")
endif()
add_test(NAME cli COMMAND ${stone_python} ${CMAKE_CURRENT_SOURCE_DIR}/cli_test.py $<TARGET_FILE:stonec> ${CMAKE_CURRENT_SOURCE_DIR}/golden)
