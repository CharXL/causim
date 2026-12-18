# SPDX-License-Identifier: Apache-2.0
# Zephyr native_sim module build for deterministic-bus (libdetbus + nsi bridge)

if(CONFIG_DETBUS_NSI)
  get_filename_component(DETBUS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

  zephyr_library_named(detbus_nsi)

  zephyr_include_directories(
    ${DETBUS_ROOT}/include
    ${CMAKE_CURRENT_LIST_DIR}/include
    ${NSI_DIR}/common/src/include
    ${NSI_DIR}/native/src/include
  )

  zephyr_library_include_directories(
    ${DETBUS_ROOT}/src
  )

  zephyr_library_compile_definitions(DETBUS_NO_FIBERS=1)

  zephyr_library_sources(
    ${DETBUS_ROOT}/src/kernel/prng.c
    ${DETBUS_ROOT}/src/kernel/sim.c
    ${DETBUS_ROOT}/src/vbus/vbus.c
    ${DETBUS_ROOT}/src/virq/virq.c
    ${DETBUS_ROOT}/src/checker/checker.c
    ${DETBUS_ROOT}/src/trace/trace.c
    ${DETBUS_ROOT}/src/scenario/scenario.c
    ${DETBUS_ROOT}/src/bricks/bricks.c
    ${CMAKE_CURRENT_LIST_DIR}/src/detbus_nsi_bridge.c
  )

  # Runner-side HW event hook so nsi_hw_scheduler collects our NSI_HW_EVENT section.
  target_sources(native_simulator INTERFACE
    ${CMAKE_CURRENT_LIST_DIR}/src/detbus_nsi_hw_bottom.c
  )
endif()
