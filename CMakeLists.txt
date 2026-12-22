cmake_minimum_required(VERSION 3.16)
project(causim VERSION 0.4.0 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(CAUSIM_ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)
option(CAUSIM_ENABLE_COVERAGE "Enable compiler edge coverage instrumentation for guided DST" OFF)
option(CAUSIM_BUILD_TESTS "Build unit tests" ON)
option(CAUSIM_BUILD_EXAMPLES "Build example bug zoos & co-sim demo" ON)
option(CAUSIM_ENABLE_FIBERS "Enable built-in x86_64 assembly fiber scheduler" ON)

set(CAUSIM_CORE_SOURCES
    src/kernel/prng.c
    src/kernel/sim.c
    src/vbus/vbus.c
    src/virq/virq.c
    src/checker/checker.c
    src/trace/trace.c
    src/scenario/scenario.c
    src/bricks/bricks.c
    src/coverage/coverage.c
)

if(CAUSIM_ENABLE_FIBERS)
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
        message(FATAL_ERROR
            "Built-in fiber backend requires x86_64. Pass -DCAUSIM_ENABLE_FIBERS=OFF for external-clock mode.")
    endif()
    list(APPEND CAUSIM_CORE_SOURCES src/kernel/ctx_x86_64.S)
endif()

add_library(causim STATIC ${CAUSIM_CORE_SOURCES})

if(NOT CAUSIM_ENABLE_FIBERS)
    target_compile_definitions(causim PUBLIC CAUSIM_NO_FIBERS=1)
endif()

target_include_directories(causim
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(causim PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion>
)

if(CAUSIM_ENABLE_SANITIZERS)
    target_compile_options(causim PUBLIC
        $<$<COMPILE_LANGUAGE:C>:-fsanitize=address,undefined -fno-omit-frame-pointer>
    )
    target_link_options(causim PUBLIC -fsanitize=address,undefined)
endif()

# Export compiler edge-coverage flag to consumers (Clang: trace-pc-guard, GCC: trace-pc)
# while keeping libcausim's own coverage runtime uninstrumented to avoid self-recursion.
if(CAUSIM_ENABLE_COVERAGE)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        set(CAUSIM_COV_FLAG "-fsanitize-coverage=trace-pc-guard")
    else()
        set(CAUSIM_COV_FLAG "-fsanitize-coverage=trace-pc")
    endif()
    target_compile_options(causim INTERFACE $<$<COMPILE_LANGUAGE:C>:${CAUSIM_COV_FLAG}>)
endif()

# Backend 3: Lockstep Co-Sim RPC library for QEMU / Renode / external emulators
add_library(causim_cosim STATIC
    backends/qemu_cosim/src/causim_cosim.c
)
target_include_directories(causim_cosim
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/backends/qemu_cosim/include>
)
target_link_libraries(causim_cosim PUBLIC causim)
target_compile_options(causim_cosim PRIVATE
    -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
)

if(CAUSIM_BUILD_EXAMPLES)
    if(CAUSIM_ENABLE_FIBERS)
        add_executable(ring_bug_zoo
            examples/ring_bug_zoo/ring_driver.c
            examples/ring_bug_zoo/ring_firmware.c
            examples/ring_bug_zoo/main.c
        )
        target_link_libraries(ring_bug_zoo PRIVATE causim)
        target_compile_options(ring_bug_zoo PRIVATE -Wall -Wextra -Werror -Wpedantic)
    endif()

    add_executable(cosim_qemu_demo
        examples/cosim_qemu_demo/main.c
    )
    target_link_libraries(cosim_qemu_demo PRIVATE causim_cosim)
    target_compile_options(cosim_qemu_demo PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

if(CAUSIM_BUILD_TESTS)
    enable_testing()

    if(CAUSIM_ENABLE_FIBERS)
        set(CAUSIM_TEST_TARGETS
            test_kernel
            test_vbus
            test_virq
            test_bug_zoo
        )

        add_executable(test_kernel tests/test_kernel.c)
        add_executable(test_vbus tests/test_vbus.c)
        add_executable(test_virq tests/test_virq.c)
        add_executable(test_bug_zoo
            tests/test_bug_zoo.c
            examples/ring_bug_zoo/ring_driver.c
            examples/ring_bug_zoo/ring_firmware.c
        )
        target_include_directories(test_bug_zoo PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/ring_bug_zoo
        )

        foreach(t ${CAUSIM_TEST_TARGETS})
            target_link_libraries(${t} PRIVATE causim)
            target_compile_options(${t} PRIVATE -Wall -Wextra -Werror -Wpedantic)
            add_test(NAME ${t} COMMAND ${t})
        endforeach()
    endif()

    add_executable(test_bricks_scenario tests/test_bricks_scenario.c)
    target_link_libraries(test_bricks_scenario PRIVATE causim)
    target_compile_options(test_bricks_scenario PRIVATE -Wall -Wextra -Werror -Wpedantic)
    add_test(NAME test_bricks_scenario COMMAND test_bricks_scenario)

    add_executable(test_cosim tests/test_cosim.c)
    target_link_libraries(test_cosim PRIVATE causim_cosim)
    target_compile_options(test_cosim PRIVATE -Wall -Wextra -Werror -Wpedantic)
    add_test(NAME test_cosim COMMAND test_cosim)
endif()
