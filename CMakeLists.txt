cmake_minimum_required(VERSION 3.16)
project(deterministic-bus VERSION 0.2.0 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(DETBUS_ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)
option(DETBUS_BUILD_TESTS "Build unit tests" ON)
option(DETBUS_BUILD_EXAMPLES "Build example bug zoos" ON)

if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    message(FATAL_ERROR "deterministic-bus (detbus) currently supports x86_64 assembly fiber backend only.")
endif()

add_library(detbus STATIC
    src/kernel/ctx_x86_64.S
    src/kernel/prng.c
    src/kernel/sim.c
    src/vbus/vbus.c
    src/virq/virq.c
    src/checker/checker.c
    src/trace/trace.c
)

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

add_library(detbus_zephyr STATIC
    adapters/zephyr/src/detbus_zephyr_adapter.c
)
target_include_directories(detbus_zephyr
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/adapters/zephyr/include>
)
target_link_libraries(detbus_zephyr PUBLIC detbus)
target_compile_options(detbus_zephyr PRIVATE
    -Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
)

if(DETBUS_BUILD_EXAMPLES)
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

    add_executable(zephyr_mbox_demo
        examples/zephyr_mbox_demo/demo_mbox_fw.c
        examples/zephyr_mbox_demo/main.c
    )
    target_link_libraries(zephyr_mbox_demo PRIVATE detbus_zephyr)
    target_compile_options(zephyr_mbox_demo PRIVATE -Wall -Wextra -Werror -Wpedantic)
endif()

if(DETBUS_BUILD_TESTS)
    enable_testing()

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

    add_executable(test_zephyr_adapter
        tests/test_zephyr_adapter.c
        examples/zephyr_mbox_demo/demo_mbox_fw.c
    )
    target_include_directories(test_zephyr_adapter PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/examples/zephyr_mbox_demo
    )
    target_link_libraries(test_zephyr_adapter PRIVATE detbus_zephyr)
    target_compile_options(test_zephyr_adapter PRIVATE -Wall -Wextra -Werror -Wpedantic)
    add_test(NAME test_zephyr_adapter COMMAND test_zephyr_adapter)
endif()
