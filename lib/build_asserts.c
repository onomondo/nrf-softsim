/*
 * SPDX-FileCopyrightText: Copyright (c) 2023 Onomondo ApS
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <autoconf.h>

#include <onomondo/utils/ss_profile.h>

/* The LFS backend needs the larger nvs_storage from the dts/softsim/storage-48k*.overlay files,
 * which the module's sysbuild hook applies when building with -DCONFIG_SOFTSIM_FS_LFS=y.
 */
#if defined(CONFIG_SOFTSIM_FS_LFS)
#define EXPECTED_PARTITION_SIZE 0xc000
#else
#define EXPECTED_PARTITION_SIZE 0x8000
#endif

/* nrf_softsim_provision() validates the parsed profile by indexing the KI/OPc pair in
 * A001 and the KIC/KID pair in A004. Pin those layouts so a submodule bump that moves
 * them fails the build instead of silently reading the wrong bytes. */
BUILD_ASSERT(2 * KEY_SIZE <= A001_LEN, "SoftSIM: A001 layout changed");
BUILD_ASSERT(A004_HEADER_SIZE + 2 * KEY_SIZE <= A004_LEN, "SoftSIM: A004 layout changed");

/* The Kconfig range also admits the idle priority, which Kconfig cannot exclude. */
BUILD_ASSERT(CONFIG_SOFTSIM_THREAD_PRIORITY <= K_LOWEST_APPLICATION_THREAD_PRIO,
	     "SoftSIM: thread priority must be below the idle priority");

/* In NCS, when NVS backend for Settings is chosen, `nvs_partition` partition is not included by
 * the Partition Manager.
 * `nvs_storage` partition is required by SoftSIM. FCB backend for Settings should be used instead
 * of NVS backend. Devicetree partitioning has no such restriction.
 */
#if CONFIG_SETTINGS_NVS && CONFIG_PARTITION_MANAGER_ENABLED
BUILD_ASSERT(0, "SoftSIM: Please disable CONFIG_SETTINGS_NVS. Choose CONFIG_SETTINGS_FCB instead.");
#elif CONFIG_PARTITION_MANAGER_ENABLED
BUILD_ASSERT(CONFIG_PM_PARTITION_SIZE_NVS_STORAGE == EXPECTED_PARTITION_SIZE,
	     "SoftSIM: "
	     "nvs_partition size is not valid. "
	     "Please reconfigure the project.");
#else
/* Devicetree partitioning: the nvs_storage partition must be declared, e.g. by
 * including <softsim/nrf91_softsim_partitions.dtsi> from a board overlay.
 */
BUILD_ASSERT(DT_NODE_EXISTS(DT_NODELABEL(nvs_storage)),
	     "SoftSIM: "
	     "No nvs_storage partition in the devicetree. "
	     "Include a SoftSIM partition layout from your board overlay.");
#if DT_NODE_EXISTS(DT_NODELABEL(nvs_storage))
#if defined(CONFIG_SOFTSIM_FS_LFS)
/* The 48 kB overlay is applied by the sysbuild hook, which only sees
 * CONFIG_SOFTSIM_FS_LFS when it is passed on the command line. */
BUILD_ASSERT(DT_REG_SIZE(DT_NODELABEL(nvs_storage)) == EXPECTED_PARTITION_SIZE,
	     "SoftSIM: LittleFS needs a 48 kB nvs_storage partition. Enable it with "
	     "-DCONFIG_SOFTSIM_FS_LFS=y on the west build command line (not in prj.conf "
	     "or an overlay .conf), so sysbuild applies dts/softsim/storage-48k*.overlay.");
#else
BUILD_ASSERT(DT_REG_SIZE(DT_NODELABEL(nvs_storage)) == EXPECTED_PARTITION_SIZE,
	     "SoftSIM: "
	     "nvs_storage partition size is not valid. "
	     "Please reconfigure the project.");
#endif
#endif
#if defined(CONFIG_BOOTLOADER_MCUBOOT)
/* Catches enabling MCUboot on the DKs without switching the application to
 * the MCUboot partition layout (the no-bootloader layout has no
 * boot_partition). */
BUILD_ASSERT(DT_NODE_EXISTS(DT_NODELABEL(boot_partition)),
	     "SoftSIM: "
	     "MCUboot is enabled but the devicetree has no boot_partition. "
	     "Build with -DEXTRA_DTC_OVERLAY_FILE=mcuboot-partitions.overlay.");
#endif
/* The settings backends use the zephyr,settings-partition chosen node, or
 * storage_partition without one. In the SoftSIM layouts the storage_partition
 * label sits on the nvs_storage node (TF-M derives its non-secure SPU flash
 * region from that label) or a custom layout may instead make storage_partition
 * a container holding nvs_storage. Either way, a settings backend on that node
 * would write into the SoftSIM filesystem. */
#if defined(CONFIG_SETTINGS_NVS) || defined(CONFIG_SETTINGS_FCB) || defined(CONFIG_SETTINGS_ZMS)
#if DT_HAS_CHOSEN(zephyr_settings_partition)
#define SOFTSIM_SETTINGS_PARTITION DT_CHOSEN(zephyr_settings_partition)
#elif DT_NODE_EXISTS(DT_NODELABEL(storage_partition))
#define SOFTSIM_SETTINGS_PARTITION DT_NODELABEL(storage_partition)
#endif
#if defined(SOFTSIM_SETTINGS_PARTITION) && DT_NODE_EXISTS(DT_NODELABEL(nvs_storage))
BUILD_ASSERT(!DT_SAME_NODE(SOFTSIM_SETTINGS_PARTITION, DT_NODELABEL(nvs_storage)) &&
		     !DT_SAME_NODE(SOFTSIM_SETTINGS_PARTITION,
				   DT_PARENT(DT_NODELABEL(nvs_storage))),
	     "SoftSIM: "
	     "The settings partition is, or contains, the SoftSIM nvs_storage partition. "
	     "Define a dedicated settings partition and select it with zephyr,settings-partition.");
#endif
#endif
#endif
