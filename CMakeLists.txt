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

if(CONFIG_SOFTSIM_FS_LFS AND CONFIG_PARTITION_MANAGER_ENABLED)
  message(FATAL_ERROR "SoftSIM: the LittleFS backend (CONFIG_SOFTSIM_FS_LFS) needs "
    "devicetree partitioning; it does not support the Partition Manager. "
    "Drop -DSB_CONFIG_PARTITION_MANAGER=y or use the NVS backend.")
endif()

if(CONFIG_SOFTSIM AND NOT CONFIG_PARTITION_MANAGER_ENABLED)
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

  # The template image matches the selected filesystem backend; the LittleFS image
  # (lfs_SoftSIM.bin) is built for the 48 kB nvs_storage of the storage-48k overlays.
  if(CONFIG_SOFTSIM_FS_LFS)
    set(_softsim_template_bin ${CMAKE_CURRENT_LIST_DIR}/lib/profile/lfs_SoftSIM.bin)
  else()
    set(_softsim_template_bin ${CMAKE_CURRENT_LIST_DIR}/lib/profile/template.bin)
  endif()

  set(_softsim_template_hex ${CMAKE_BINARY_DIR}/onomondo-softsim/template.hex)
  add_custom_command(
    OUTPUT ${_softsim_template_hex}
    COMMAND ${CMAKE_OBJCOPY}
    --input-target=binary
    --output-target=ihex
    --change-address ${_softsim_nvs_addr}
    ${_softsim_template_bin}
    ${_softsim_template_hex}
    DEPENDS ${_softsim_template_bin}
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
