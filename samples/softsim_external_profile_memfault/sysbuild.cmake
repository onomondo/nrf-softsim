# SPDX-FileCopyrightText: Copyright (c) 2026 Onomondo ApS
# SPDX-License-Identifier: GPL-3.0-only
#
# Applies the SB_CONFIG_SOFTSIM_SAMPLE_* toggles (Kconfig.sysbuild) to the
# application image only, so MCUboot and other images stay untouched.
#
# Sysbuild resolves these per image: once <image>_<VAR> is defined, the
# generic <VAR> (e.g. -DEXTRA_CONF_FILE=...) no longer reaches the
# application. So whenever this file needs an image-scoped list, it also
# carries the generic value along. Values persist in the sysbuild cache, so
# what this file added last run is tracked and taken out again first.

# _softsim_sample_image_list(<VAR> <enabled> <items>...)
#   <image>_<VAR> = <items> (if enabled) + explicit <image>_<VAR> items + <VAR>
function(_softsim_sample_image_list var enabled)
  set(image_var ${DEFAULT_IMAGE}_${var})
  set(track_var _SOFTSIM_SAMPLE_ADDED_${image_var})

  # Explicit image-scoped items from the user: the cache minus what we added.
  set(explicit "$CACHE{${image_var}}")
  set(added "$CACHE{${track_var}}")
  if(added)
    list(REMOVE_ITEM explicit ${added})
  endif()

  set(ours "")
  if(enabled)
    set(ours ${ARGN})
  endif()

  set(value "")
  set(added "")
  if(ours OR explicit)
    set(generic "$CACHE{${var}}")
    if(ours)
      list(REMOVE_ITEM explicit ${ours})
    endif()
    set(value ${ours} ${explicit} ${generic})
    list(REMOVE_DUPLICATES value)
    set(added ${ours} ${generic})
  endif()

  get_property(type CACHE ${image_var} PROPERTY TYPE)
  if(NOT type)
    set(type STRING)
  endif()
  set(${image_var} "${value}" CACHE ${type} "" FORCE)
  set(${track_var} "${added}" CACHE INTERNAL "")
endfunction()

# --- Memfault ----------------------------------------------------------------
# Placed before the generic -DEXTRA_CONF_FILE fragments, so those (e.g. the
# fixed release version from memfault_release.sh) still override it.
set(_softsim_memfault_confs
  ${APP_DIR}/overlay-memfault.conf
  ${APP_DIR}/memfault-key.conf
)
set(_softsim_mcuboot_overlay ${APP_DIR}/mcuboot-partitions.overlay)

if(SB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT)
  if(NOT EXISTS ${APP_DIR}/memfault-key.conf)
    message(FATAL_ERROR "SB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT=y needs "
      "${APP_DIR}/memfault-key.conf (kept out of git) containing:\n"
      "  CONFIG_MEMFAULT_NCS_PROJECT_KEY=\"<your Memfault project key>\"\n"
      "or build without Memfault: -DSB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT=n")
  endif()
  if(NOT SB_CONFIG_BOOTLOADER_MCUBOOT)
    message(WARNING "Memfault without MCUboot: crash reports and metrics work, "
      "FOTA does not (SB_CONFIG_BOOTLOADER is not MCUboot).")
  endif()
endif()

# A Memfault build with modem tracing is a debugging build: stop the periodic
# FOTA check from replacing it with a deployed release that has no tracing.
set(_softsim_app_confs "")
if(SB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT)
  list(APPEND _softsim_app_confs ${_softsim_memfault_confs})
  if(SB_CONFIG_SOFTSIM_SAMPLE_MODEM_TRACE)
    list(APPEND _softsim_app_confs ${APP_DIR}/overlay-modem-trace.conf)
  endif()
endif()
set(_softsim_have_confs OFF)
if(_softsim_app_confs)
  set(_softsim_have_confs ON)
endif()
# One call per variable: the helper tracks what it added per variable.
_softsim_sample_image_list(EXTRA_CONF_FILE ${_softsim_have_confs} ${_softsim_app_confs})

# Toggling Memfault switches the bootloader, and an existing build directory
# cannot follow: TF-M keeps its MCUboot settings and fails to compile against
# the new partition layout. Stop early with the fix instead.
set(_softsim_mcuboot OFF)
if(SB_CONFIG_BOOTLOADER_MCUBOOT)
  set(_softsim_mcuboot ON)
endif()
if(DEFINED CACHE{_SOFTSIM_SAMPLE_LAST_MCUBOOT}
   AND NOT "$CACHE{_SOFTSIM_SAMPLE_LAST_MCUBOOT}" STREQUAL "${_softsim_mcuboot}")
  message(FATAL_ERROR "The bootloader changed (MCUboot: "
    "$CACHE{_SOFTSIM_SAMPLE_LAST_MCUBOOT} -> ${_softsim_mcuboot}), e.g. by "
    "toggling SB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT. That needs a pristine build: "
    "add -p (west build -p ...).")
endif()
set(_SOFTSIM_SAMPLE_LAST_MCUBOOT "${_softsim_mcuboot}" CACHE INTERNAL "")

# The DKs boot without a bootloader by default; their MCUboot layout is opt-in.
# The Thingy:91 (X) partition layouts already reserve MCUboot's slots.
set(_softsim_dk_mcuboot OFF)
if(SB_CONFIG_BOOTLOADER_MCUBOOT AND BOARD MATCHES "^nrf91[0-9]+dk$")
  set(_softsim_dk_mcuboot ON)
endif()
_softsim_sample_image_list(EXTRA_DTC_OVERLAY_FILE ${_softsim_dk_mcuboot}
  ${_softsim_mcuboot_overlay})

# --- Modem traces ------------------------------------------------------------
# CMakeLists.txt drops the image's pinned SNIPPET, so this applies on re-runs
# too, without a pristine build.
_softsim_sample_image_list(SNIPPET "${SB_CONFIG_SOFTSIM_SAMPLE_MODEM_TRACE}"
  softsim-modem-trace-uart)
