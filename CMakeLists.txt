# SPDX-FileCopyrightText: Copyright (c) 2023 Onomondo ApS
# SPDX-License-Identifier: GPL-3.0-only

add_subdirectory_ifdef(CONFIG_SOFTSIM lib)

# A kernel pool this large is usually left over from sizing it for SoftSIM.
# Warn, not assert: an application may legitimately need that much itself.
if(CONFIG_SOFTSIM AND CONFIG_HEAP_MEM_POOL_SIZE GREATER_EQUAL 30000)
  message(WARNING "SoftSIM allocates from CONFIG_SOFTSIM_HEAP_SIZE, not the kernel heap. "
    "CONFIG_HEAP_MEM_POOL_SIZE=${CONFIG_HEAP_MEM_POOL_SIZE} sizes your application's own "
    "k_malloc use only -- see 'Migrating from 6.1.1 and earlier' in docs/integration.md.")
endif()

if(CONFIG_SOFTSIM AND NOT CONFIG_PARTITION_MANAGER_ENABLED)
  # Fail the build if an overlay or snippet pushes the application RAM past the
  # non-secure SRAM region. Such an image links, then bus-faults at boot when
  # malloc_prepare() claims "the rest of RAM". The NCS nrf91-modem-trace-*
  # snippets do this with nrf91_softsim_sram.dtsi: they hardcode sram0_ns_app
  # for a non-secure region starting at 0x2000_8000, not 0x2000_c000.
  dt_nodelabel(_softsim_ns_path     NODELABEL sram0_ns)
  dt_nodelabel(_softsim_ns_app_path NODELABEL sram0_ns_app)
  if(_softsim_ns_path AND _softsim_ns_app_path)
    dt_reg_addr(_softsim_ns_addr     PATH ${_softsim_ns_path})
    dt_reg_size(_softsim_ns_size     PATH ${_softsim_ns_path})
    dt_reg_addr(_softsim_ns_app_addr PATH ${_softsim_ns_app_path})
    dt_reg_size(_softsim_ns_app_size PATH ${_softsim_ns_app_path})
    math(EXPR _softsim_ns_end     "${_softsim_ns_addr} + ${_softsim_ns_size}")
    math(EXPR _softsim_ns_app_end "${_softsim_ns_app_addr} + ${_softsim_ns_app_size}")
    if(_softsim_ns_app_end GREATER _softsim_ns_end)
      math(EXPR _softsim_ns_end_hex     "${_softsim_ns_end}"     OUTPUT_FORMAT HEXADECIMAL)
      math(EXPR _softsim_ns_app_end_hex "${_softsim_ns_app_end}" OUTPUT_FORMAT HEXADECIMAL)
      message(FATAL_ERROR "SoftSIM: application RAM (sram0_ns_app) ends at "
        "${_softsim_ns_app_end_hex}, past the non-secure SRAM region ending at "
        "${_softsim_ns_end_hex}; the image would fault at boot. A snippet that "
        "assumes the stock NCS SRAM layout is the usual cause: for modem tracing "
        "use the softsim-modem-trace-uart snippet from "
        "samples/softsim_external_profile_memfault/snippets/ instead of "
        "nrf91-modem-trace-uart.")
    endif()
  endif()

  # Devicetree partitioning: generate the template SoftSIM filesystem hex at
  # the nvs_storage partition address. (With the deprecated Partition Manager
  # this is done in sysbuild/CMakeLists.txt from PM's computed address.)
  dt_nodelabel(_softsim_nvs_path NODELABEL nvs_storage)
  if(NOT _softsim_nvs_path)
    message(FATAL_ERROR "SoftSIM: no nvs_storage partition in the devicetree. "
      "Include a SoftSIM partition layout, e.g. "
      "#include <softsim/nrf91_softsim_partitions.dtsi> in your board overlay.")
  endif()
  dt_reg_addr(_softsim_nvs_addr PATH ${_softsim_nvs_path})

  set(_softsim_template_hex ${CMAKE_BINARY_DIR}/onomondo-softsim/template.hex)
  add_custom_command(
    OUTPUT ${_softsim_template_hex}
    COMMAND ${CMAKE_OBJCOPY}
    --input-target=binary
    --output-target=ihex
    --change-address ${_softsim_nvs_addr}
    ${CMAKE_CURRENT_LIST_DIR}/lib/profile/template.bin
    ${_softsim_template_hex}
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/lib/profile/template.bin
  )
  add_custom_target(onomondo_softsim_template ALL DEPENDS ${_softsim_template_hex})

  if(CONFIG_SOFTSIM_FLASH_BUNDLED_HEX)
    # Make west flash program the bundled sysbuild artifact (firmware +
    # template) instead of TF-M's tfm_merged.hex, which lacks the template --
    # a fresh device flashed without the template fails SoftSIM FS init.
    # The Partition Manager flow did the equivalent via its own merged.hex.
    # The ../ hop is coupled to sysbuild/CMakeLists.txt writing the artifact
    # to its ${CMAKE_BINARY_DIR}/merged.hex: sysbuild nests each image's
    # build directory one level below its own.
    cmake_path(SET _softsim_merged_hex NORMALIZE ${CMAKE_BINARY_DIR}/../merged.hex)
    set_property(TARGET runners_yaml_props_target PROPERTY hex_file ${_softsim_merged_hex})
  endif()
endif()
