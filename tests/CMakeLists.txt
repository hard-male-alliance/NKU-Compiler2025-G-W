find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)

# Compare forward and reverse dominance with an independent reachability oracle.
add_executable(dominance_test dominance_test.cpp)
target_link_libraries(dominance_test PRIVATE sysy_options sysy_utils)
add_test(NAME lab4-dominance COMMAND dominance_test)
set_tests_properties(lab4-dominance PROPERTIES TIMEOUT 30)

add_executable(optimizer_ir_test optimizer_ir_test.cpp)
target_link_libraries(optimizer_ir_test PRIVATE sysy_options sysy_interfaces sysy_utils sysy_frontend sysy_middleend)
add_dependencies(optimizer_ir_test sysy_parser_generated)
add_test(NAME lab4-ir COMMAND optimizer_ir_test)
set_tests_properties(lab4-ir PROPERTIES TIMEOUT 10)

# Exercise the rebuilt C runtime through an executable, not just archive creation.
add_executable(runtime_smoke runtime_smoke.c)
target_link_libraries(runtime_smoke PRIVATE sysy_runtime)

# The legacy backend uses static registration; verify neither target is discarded.
add_executable(registry_smoke registry_smoke.cpp)
target_link_libraries(registry_smoke PRIVATE sysy_options sysy_interfaces sysy_utils
    sysy_frontend sysy_middleend sysy_backend)
add_dependencies(registry_smoke sysy_parser_generated)
add_test(NAME backend-registration COMMAND registry_smoke)

add_executable(register_allocator_test register_allocator_test.cpp)
target_link_libraries(register_allocator_test PRIVATE sysy_options sysy_interfaces sysy_utils
    sysy_frontend sysy_middleend sysy_backend)
add_dependencies(register_allocator_test sysy_parser_generated)
add_test(NAME lab5-register-allocation COMMAND register_allocator_test)
set_tests_properties(lab5-register-allocation PROPERTIES TIMEOUT 30)

add_executable(reciprocal_test reciprocal_test.cpp)
target_link_libraries(reciprocal_test PRIVATE sysy_options)
add_test(NAME lab5-signed-division COMMAND reciprocal_test)
set_tests_properties(lab5-signed-division PROPERTIES TIMEOUT 10)

# Explicit NDEBUG covers fatal TODO/ERROR semantics even in a Debug configuration.
add_executable(diagnostic_smoke diagnostic_smoke.cpp)
target_link_libraries(diagnostic_smoke PRIVATE sysy_options)
target_compile_definitions(diagnostic_smoke PRIVATE NDEBUG)

add_test(NAME build-user-journey
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/build_smoke.py"
        --compiler "$<TARGET_FILE:compiler>"
        --runtime "$<TARGET_FILE:runtime_smoke>"
        --diagnostic "$<TARGET_FILE:diagnostic_smoke>"
        --work-dir "${CMAKE_CURRENT_BINARY_DIR}"
)
set_tests_properties(backend-registration build-user-journey PROPERTIES TIMEOUT 30)

# Keep the supplied Lab1 expected outputs immutable and compare all columns.
foreach(fixture IN ITEMS simple witharray withfloat)
    add_test(NAME lexer-fixture-${fixture}
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lexer_test.py"
            --compiler "$<TARGET_FILE:compiler>" --work-dir "${CMAKE_CURRENT_BINARY_DIR}"
            --fixture "${fixture}")
    set_tests_properties(lexer-fixture-${fixture} PROPERTIES TIMEOUT 15)
endforeach()
add_test(NAME lexer-boundaries
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lexer_test.py"
        --compiler "$<TARGET_FILE:compiler>" --work-dir "${CMAKE_CURRENT_BINARY_DIR}"
        --boundaries)
set_tests_properties(lexer-boundaries PROPERTIES TIMEOUT 45)

add_executable(lexer_state_smoke lexer_state_smoke.cpp)
target_link_libraries(lexer_state_smoke PRIVATE sysy_options sysy_interfaces sysy_utils
    sysy_frontend sysy_middleend sysy_backend)
add_dependencies(lexer_state_smoke sysy_parser_generated)
add_test(NAME lexer-state COMMAND lexer_state_smoke)
set_tests_properties(lexer-state PROPERTIES TIMEOUT 10)

foreach(fixture IN ITEMS simple witharray withfloat)
    add_test(NAME parser-fixture-${fixture}
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/parser_test.py"
            --compiler "$<TARGET_FILE:compiler>" --work-dir "${CMAKE_CURRENT_BINARY_DIR}"
            --fixture "${fixture}")
    set_tests_properties(parser-fixture-${fixture} PROPERTIES TIMEOUT 15)
endforeach()
add_test(NAME parser-properties
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/parser_test.py"
        --compiler "$<TARGET_FILE:compiler>" --work-dir "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(parser-properties PROPERTIES TIMEOUT 45)

# Host-only developers need no cross tools; a complete WSL environment gets E2E checks.
find_program(SYSY_TEST_CLANG NAMES clang)
find_program(SYSY_TEST_LLVM_AS NAMES llvm-as)
find_program(SYSY_TEST_QEMU_ARM NAMES qemu-aarch64)
find_program(SYSY_TEST_QEMU_RISCV NAMES qemu-riscv64)
if(SYSY_TEST_CLANG)
    set(native_assembler --clang "${SYSY_TEST_CLANG}")
endif()
add_test(NAME lab5-assembly
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/backend_assembly_test.py"
        --compiler "$<TARGET_FILE:compiler>" --work-dir "${CMAKE_CURRENT_BINARY_DIR}" ${native_assembler})
set_tests_properties(lab5-assembly PROPERTIES TIMEOUT 30)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND SYSY_TEST_CLANG AND SYSY_TEST_LLVM_AS
        AND SYSY_TEST_QEMU_ARM AND SYSY_TEST_QEMU_RISCV
        AND TARGET sysy_runtime_aarch64 AND TARGET sysy_runtime_riscv64)
    add_test(NAME toolchain-user-journey
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/toolchain_smoke.py"
            --build-dir "${PROJECT_BINARY_DIR}")
    # Classroom helpers locate their tools by name. Honor the directories
    # detected at configure time even if a different shell launches CTest.
    set_tests_properties(toolchain-user-journey PROPERTIES TIMEOUT 90)
    foreach(tool IN ITEMS SYSY_AARCH64_CC SYSY_RISCV_CC SYSY_TEST_QEMU_ARM SYSY_TEST_QEMU_RISCV
            SYSY_TEST_CLANG SYSY_TEST_LLVM_AS)
        get_filename_component(tool_dir "${${tool}}" DIRECTORY)
        set_property(TEST toolchain-user-journey APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${tool_dir}")
    endforeach()
endif()

function(add_native_journey arch cc runner archive)
    if(TARGET sysy_runtime_${arch} AND cc AND runner)
        add_test(NAME lab5-${arch}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lab5_test.py"
                --compiler "$<TARGET_FILE:compiler>" --work-dir "${CMAKE_CURRENT_BINARY_DIR}/lab5-${arch}"
                --target "${arch}" --cc "${cc}" --runner "${runner}"
                --runtime "${PROJECT_BINARY_DIR}/lib/${archive}")
        set_tests_properties(lab5-${arch} PROPERTIES TIMEOUT 90)
    endif()
endfunction()
add_native_journey(aarch64 "${SYSY_AARCH64_CC}" "${SYSY_TEST_QEMU_ARM}" libsysy_aarch.a)
add_native_journey(riscv64 "${SYSY_RISCV_CC}" "${SYSY_TEST_QEMU_RISCV}" libsysy_riscv.a)

add_test(NAME lab3-semantics
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lab3_test.py"
        --compiler "$<TARGET_FILE:compiler>" --work-dir "${PROJECT_SOURCE_DIR}/.temp")
set_tests_properties(lab3-semantics PROPERTIES TIMEOUT 45)

if(SYSY_TEST_CLANG)
    add_test(NAME lab3-tensor-journey
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lab3_test.py"
            --compiler "$<TARGET_FILE:compiler>" --work-dir "${PROJECT_SOURCE_DIR}/.temp"
            --clang "${SYSY_TEST_CLANG}" --runtime "$<TARGET_FILE:sysy_runtime>")
    set_tests_properties(lab3-tensor-journey PROPERTIES TIMEOUT 90)

    if(SYSY_TEST_LLVM_AS)
        set(lab4_verifier --llvm-as "${SYSY_TEST_LLVM_AS}")
    endif()
    foreach(suite IN ITEMS fixtures properties)
        add_test(NAME lab4-${suite}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lab4_test.py"
                --suite "${suite}" --compiler "$<TARGET_FILE:compiler>"
                --clang "${SYSY_TEST_CLANG}" --runtime "$<TARGET_FILE:sysy_runtime>"
                --output-dir "${CMAKE_CURRENT_BINARY_DIR}/lab4-${suite}" ${lab4_verifier})
        set_tests_properties(lab4-${suite} PROPERTIES TIMEOUT 90)
    endforeach()
endif()
