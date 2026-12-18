cmake_minimum_required(VERSION 3.16)
project(deterministic-bus VERSION 0.4.0 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(DETBUS_ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)
option(DETBUS_BUILD_TESTS "Build unit tests" ON)
option(DETBUS_BUILD_EXAMPLES "Build example bug zoos & co-sim demo" ON)
option(DETBUS_ENABLE_FIBERS "Enable built-in x86_64 assembly fiber scheduler" ON)

set(DETBUS_CORE_SOURCES
    src/kernel/prng.c
    src/kernel/sim.c
    src/vbus/vbus.c
    src/virq/virq.c
    src/checker/checker.c
    src/trace/trace.c
    src/scenario/scenario.c
    src/bricks/bricks.c
)

if(DETBUS_ENABLE_FIBERS)
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
        message(FATAL_ERROR
            "Built-in fiber backend requires x86_64. Pass -DDETBUS_ENABLE_FIBERS=OFF for external-clock mode.")
    endif()
    list(APPEND DETBUS_CORE_SOURCES src/kernel/ctx_x86_64.S)
endif()

add_library(detbus STATIC ${DETBUS_CORE_SOURCES})

if(NOT DETBUS_ENABLE_FIBERS)
    target_compile_definitions(detbus PUBLIC DETBUS_NO_FIBERS=1)
endif()

target_include_directories(detbus
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(detbus PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion>
)

if(DETBUS_ENABLE_SANITIZERS)
    target_compile_options(detbus PUBLIC
        $<$<COMPILE_LANGUAGE:C>:-fsanitize=address,undefined -fno-omit-frame-pointer>
    )
    target_link_options(detbus PUBLIC -fsanitize=address,undefined)
endif()

# Backend 3: Lockstep Co-Sim RPC library for QEMU / Renode / external emulators
add_library(detbus_cosim STATIC
    backends/qemu_cosim/src/detbus_cosim.c
)
target_include_directories(detbus_cosim
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/backends/qemu_cosim/include>
)
target_link_libraries(detbus_cosim PUBLIC detbus)
target_compile_options(detbus_cosim PRIVATE
    -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
)

if(DETBUS_BUILD_EXAMPLES)
    if(DETBUS_ENABLE_FIBERS)
        add_executable(ring_bug_zoo
            examples/ring_bug_zoo/ring_driver.c
            examples/ring_bug_zoo/ring_firmware.c
            examples/ring_bug_zoo/main.c
        )
        target_link_libraries(ring_bug_zoo PRIVATE detbus)
        target_compile_options(ring_bug_zoo PRIVATE -Wall -Wextra -Werror -Wpedantic)

        add_executable(ras_fault_zoo
            examples/ras_fault_zoo/ras_sim.c
            examples/ras_fault_zoo/main.c
        )
        target_link_libraries(ras_fault_zoo PRIVATE detbus)
        target_compile_options(ras_fault_zoo PRIVATE -Wall -Wextra -Werror -Wpedantic)
    endif()

    add_executable(cosim_qemu_demo
        examples/cosim_qemu_demo/main.c
    )
    target_link_libraries(cosim_qemu_demo PRIVATE detbus_cosim)
    target_compile_options(cosim_qemu_demo PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

if(DETBUS_BUILD_TESTS)
    enable_testing()

    if(DETBUS_ENABLE_FIBERS)
        set(DETBUS_TEST_TARGETS
            test_kernel
            test_vbus
            test_virq
            test_bug_zoo
            test_ras_zoo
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

        add_executable(test_ras_zoo
            tests/test_ras_zoo.c
            examples/ras_fault_zoo/ras_sim.c
        )
        target_include_directories(test_ras_zoo PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/examples/ras_fault_zoo
        )

        foreach(t ${DETBUS_TEST_TARGETS})
            target_link_libraries(${t} PRIVATE detbus)
            target_compile_options(${t} PRIVATE -Wall -Wextra -Werror -Wpedantic)
            add_test(NAME ${t} COMMAND ${t})
        endforeach()
    endif()

    add_executable(test_bricks_scenario tests/test_bricks_scenario.c)
    target_link_libraries(test_bricks_scenario PRIVATE detbus)
    target_compile_options(test_bricks_scenario PRIVATE -Wall -Wextra -Werror -Wpedantic)
    add_test(NAME test_bricks_scenario COMMAND test_bricks_scenario)

    add_executable(test_cosim tests/test_cosim.c)
    target_link_libraries(test_cosim PRIVATE detbus_cosim)
    target_compile_options(test_cosim PRIVATE -Wall -Wextra -Werror -Wpedantic)
    add_test(NAME test_cosim COMMAND test_cosim)
endif()
