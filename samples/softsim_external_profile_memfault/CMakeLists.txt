# SPDX-FileCopyrightText: Copyright (c) 2023-2024 Onomondo ApS
# SPDX-License-Identifier: GPL-3.0-only

cmake_minimum_required(VERSION 3.20.0)

list(APPEND OVERLAY_CONFIG "$ENV{ZEPHYR_BASE}/../modules/lib/onomondo-softsim/overlay-softsim.conf")

# The softsim-modem-trace-uart snippet lives in this sample's snippets/.
list(APPEND SNIPPET_ROOT ${CMAKE_CURRENT_LIST_DIR})

# Under sysbuild, this image's snippets come from sysbuild.cmake
# (SB_CONFIG_SOFTSIM_SAMPLE_MODEM_TRACE). Zephyr pins the first SNIPPET value
# of a build directory; drop it so toggling the option takes effect on the
# next build without a pristine rebuild.
if(SYSBUILD)
  unset(CACHED_SNIPPET CACHE)
  unset(SNIPPET CACHE)
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(softsim_memfault)

target_sources(app PRIVATE src/main.c src/profile_serial.c)
