/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Onomondo ApS
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * SoftSIM SRAM split for nRF91, shared by nrf91_softsim_sram.dtsi and the
 * softsim-modem-trace-uart snippet (in the Memfault sample's snippets/) so
 * the two cannot drift apart. All values are sizes in bytes; the nRF91 has
 * 256 kB of SRAM starting at 0x2000_0000.
 */

#ifndef SOFTSIM_NRF91_SRAM_LAYOUT_H_
#define SOFTSIM_NRF91_SRAM_LAYOUT_H_

/* Secure RAM (TF-M), matching CONFIG_PM_PARTITION_SIZE_TFM_SRAM */
#define SOFTSIM_SRAM_S_SIZE 0xc000

/* Non-secure RAM: everything above the secure region */
#define SOFTSIM_SRAM_NS_SIZE (0x40000 - SOFTSIM_SRAM_S_SIZE)

/* Modem shared memory, NCS defaults: IPC control + TX heap + RX heap */
#define SOFTSIM_MODEM_SHM_SIZE 0x4568

/* Modem shared memory with the 16 kB modem trace region, as the NCS
 * nrf91-modem-trace-* snippets lay it out (trace region at 0x4800).
 */
#define SOFTSIM_MODEM_SHM_TRACE_OFFSET 0x4800
#define SOFTSIM_MODEM_SHM_TRACE_SIZE   0x4000
#define SOFTSIM_MODEM_SHM_WITH_TRACE_SIZE                                                         \
	(SOFTSIM_MODEM_SHM_TRACE_OFFSET + SOFTSIM_MODEM_SHM_TRACE_SIZE)

#endif /* SOFTSIM_NRF91_SRAM_LAYOUT_H_ */
