# SPDX-License-Identifier: Apache-2.0
# Zephyr native_sim module build for causim (libcausim + nsi bridge)

if(CONFIG_CAUSIM_NSI)
  get_filename_component(CAUSIM_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

  zephyr_library_named(causim_nsi)

  zephyr_include_directories(
    ${CAUSIM_ROOT}/include
    ${CMAKE_CURRENT_LIST_DIR}/include
    ${NSI_DIR}/common/src/include
    ${NSI_DIR}/native/src/include
  )

  zephyr_library_include_directories(
    ${CAUSIM_ROOT}/src
  )

  zephyr_library_compile_definitions(CAUSIM_NO_FIBERS=1)

  zephyr_library_sources(
    ${CAUSIM_ROOT}/src/kernel/prng.c
    ${CAUSIM_ROOT}/src/kernel/sim.c
    ${CAUSIM_ROOT}/src/vbus/vbus.c
    ${CAUSIM_ROOT}/src/virq/virq.c
    ${CAUSIM_ROOT}/src/checker/checker.c
    ${CAUSIM_ROOT}/src/trace/trace.c
    ${CAUSIM_ROOT}/src/scenario/scenario.c
    ${CAUSIM_ROOT}/src/bricks/bricks.c
    ${CAUSIM_ROOT}/src/coverage/coverage.c
    ${CMAKE_CURRENT_LIST_DIR}/src/causim_nsi_bridge.c
  )

  # Runner-side HW event hook so nsi_hw_scheduler collects our NSI_HW_EVENT section.
  target_sources(native_simulator INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/src/causim_nsi_hw_bottom.c
  )

  if(CONFIG_CAUSIM_NSI_COVERAGE)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
      set(CAUSIM_NSI_COV_FLAG "-fsanitize-coverage=trace-pc-guard")
    else()
      set(CAUSIM_NSI_COV_FLAG "-fsanitize-coverage=trace-pc")
    endif()
    target_compile_options(app PRIVATE $<$<COMPILE_LANGUAGE:C>:${CAUSIM_NSI_COV_FLAG}>)
  endif()
endif()
