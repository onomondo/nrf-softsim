/*
 * SPDX-FileCopyrightText: Copyright (c) 2023-2026 Onomondo ApS
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include <nrf_softsim.h>
#include <modem/lte_lc.h>
#include <modem/nrf_modem_lib.h>
#include <nrf_modem_at.h>
#include <zephyr/kernel.h>
#include <zephyr/net/socket.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/reboot.h>

/* Memfault is a build-time option: -DSB_CONFIG_SOFTSIM_SAMPLE_MEMFAULT=y|n.
 * With MCUboot as well, a new image confirms itself after its first upload. */
#if defined(CONFIG_MEMFAULT)
#include <memfault/core/platform/device_info.h>
#if defined(CONFIG_BOOTLOADER_MCUBOOT)
#define CONFIRM_IMAGE_AFTER_MEMFAULT_UPLOAD 1
#include <zephyr/dfu/mcuboot.h>
#include <memfault/ports/zephyr/http.h>
#endif
#endif

#include "profile_serial.h"

LOG_MODULE_REGISTER(softsim_sample, LOG_LEVEL_INF);

/* Headroom over the full SoftSIM profile (~410 chars incl. SMSP/PIN/SMSC) */
#define PROFILE_MAX_SIZE 512

K_SEM_DEFINE(lte_connected, 0, 1); /* Semaphore to signal LTE connection established */

static int client_fd;
static struct sockaddr_storage host_addr;
static struct k_work_delayable server_transmission_work;
static const struct device *const uart_dev = DEVICE_DT_GET(DT_NODELABEL(uart0));

/* Firmware version as reported to Memfault, e.g. "0.0.2+abc123" */
static const char *fw_version(void)
{
#if defined(CONFIG_MEMFAULT)
	sMemfaultDeviceInfo info;

	memfault_platform_get_device_info(&info);
	return info.software_version;
#else
	return "(built without Memfault)";
#endif
}

static void server_transmission_work_fn(struct k_work *work)
{
	char buffer[] = "{\"message\":\"Hello from Onomondo!\"}";

	int err = send(client_fd, buffer, sizeof(buffer) - 1, 0);

	if (err < 0) {
		LOG_ERR("Failed to transmit UDP packet, %d", errno);
		k_work_schedule(&server_transmission_work, K_SECONDS(2));
		return;
	}

	static uint32_t packets_sent;

	packets_sent++;
	LOG_INF("UDP packet #%u sent (%d bytes), firmware %s", packets_sent, err, fw_version());

	k_work_schedule(&server_transmission_work, K_SECONDS(150));
}

static void work_init(void)
{
	k_work_init_delayable(&server_transmission_work, server_transmission_work_fn);
}

static void lte_handler(const struct lte_lc_evt *const evt)
{
	switch (evt->type) {
	case LTE_LC_EVT_NW_REG_STATUS:
		if ((evt->nw_reg_status != LTE_LC_NW_REG_REGISTERED_HOME) &&
		    (evt->nw_reg_status != LTE_LC_NW_REG_REGISTERED_ROAMING)) {
			break;
		}

		LOG_INF("Network registration status: %s",
			evt->nw_reg_status == LTE_LC_NW_REG_REGISTERED_HOME
				? "Connected - home network"
				: "Connected - roaming");
		k_sem_give(&lte_connected);
		break;
	case LTE_LC_EVT_PSM_UPDATE:
		LOG_INF("PSM parameter update: TAU: %d, Active time: %d", evt->psm_cfg.tau,
			evt->psm_cfg.active_time);
		break;
	case LTE_LC_EVT_EDRX_UPDATE: {
		char log_buf[60];
		ssize_t len;

		len = snprintf(log_buf, sizeof(log_buf), "eDRX parameter update: eDRX: %f, PTW: %f",
			       (double)evt->edrx_cfg.edrx, (double)evt->edrx_cfg.ptw);
		if (len > 0) {
			LOG_INF("%s", log_buf);
		}
		break;
	}
	case LTE_LC_EVT_RRC_UPDATE:
		LOG_INF("RRC mode: %s, firmware %s",
			evt->rrc_mode == LTE_LC_RRC_MODE_CONNECTED ? "Connected" : "Idle",
			fw_version());
		break;
	case LTE_LC_EVT_CELL_UPDATE:
		LOG_INF("LTE cell changed: Cell ID: %d, Tracking area: %d", evt->cell.id,
			evt->cell.tac);
		break;
	default:
		break;
	}
}

static void modem_connect(void)
{
	int err = lte_lc_connect_async(lte_handler);
	if (err) {
		LOG_ERR("Connecting to LTE network failed, error: %d", err);
		return;
	}
}

static void server_disconnect(void)
{
	(void)close(client_fd);
}

static int server_init(void)
{
	struct sockaddr_in *server4 = ((struct sockaddr_in *)&host_addr);

	server4->sin_family = AF_INET;
	server4->sin_port = htons(4321);

	inet_pton(AF_INET, "1.2.3.4", &server4->sin_addr);

	return 0;
}

static int server_connect(void)
{
	int err;

	client_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (client_fd < 0) {
		LOG_ERR("Failed to create UDP socket: %d", errno);
		err = -errno;
		goto error;
	}

	err = connect(client_fd, (struct sockaddr *)&host_addr, sizeof(struct sockaddr_in));
	if (err < 0) {
		LOG_ERR("Connect failed : %d", errno);
		goto error;
	}

	return 0;

error:
	server_disconnect();
	return err;
}

static void drain_logs_and_reboot(void)
{
	/* Flush the deferred log buffer over UART before the reboot discards it. */
	while (log_data_pending()) {
		log_process();
		k_yield();
	}
	sys_reboot(0);
}

static int provision_softsim_from_serial(void)
{
	if (!device_is_ready(uart_dev)) {
		LOG_ERR("UART device not found!");
		return -1;
	}

	char *profile = k_malloc(PROFILE_MAX_SIZE);

	if (profile == NULL) {
		LOG_ERR("Out of heap for the profile buffer; raise CONFIG_HEAP_MEM_POOL_SIZE");
		return -1;
	}

	struct rx_buf_t rx = {
		.buf = profile,
		.len = PROFILE_MAX_SIZE,
		.pos = 0,
	};

	uart_irq_callback_user_data_set(uart_dev, serial_cb, &rx);
	uart_irq_rx_enable(uart_dev);

	do {
		LOG_INF("Transfer SoftSIM profile using serial COM port, terminate by "
			"newline character (return key)");
	} while (k_sem_take(&profile_received, K_SECONDS(20)));

	LOG_INF("Profile received: %zu characters in total", rx.pos);

	uart_irq_rx_disable(uart_dev);

	/* Provision the profile to the SoftSIM filesystem */
	if (nrf_softsim_provision((uint8_t *)profile, rx.pos) != 0) {
		LOG_ERR("SoftSIM Profile provisioning failed");
	}

	k_free(profile);

#ifndef CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION
	/* Reboot to free the UART for the AT host/monitor and bring the modem up
	 * cleanly with the new SIM. With factory reset enabled we must NOT reboot
	 * here: the modem is still uninitialised (AT commands return -NRF_EPERM, i.e.
	 * -1), so the reset waits until main() has called nrf_modem_lib_init() — see
	 * nrf_softsim_just_provisioned(). */
	drain_logs_and_reboot();
#endif /* !CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION */

	return 0;
}


#if defined(CONFIRM_IMAGE_AFTER_MEMFAULT_UPLOAD)
#define CONFIRM_POST_ATTEMPTS 5
#define CONFIRM_POST_RETRY    K_SECONDS(10)

/* Confirm the running image only once it has delivered data to Memfault.
 * An image that never gets there stays unconfirmed, and MCUboot reverts
 * to the previous image on the next reboot. */
static void confirm_image_after_memfault_upload(void)
{
	if (boot_is_img_confirmed()) {
		return;
	}

	for (int i = 1; i <= CONFIRM_POST_ATTEMPTS; i++) {
		ssize_t sent = memfault_zephyr_port_post_data_return_size();

		if (sent > 0) {
			int err = boot_write_img_confirmed();

			if (err) {
				LOG_ERR("Failed to confirm image: %d", err);
			} else {
				LOG_INF("Image confirmed after Memfault upload (%d bytes)",
					(int)sent);
			}
			return;
		}

		LOG_WRN("Memfault upload attempt %d/%d: %d", i,
			CONFIRM_POST_ATTEMPTS, (int)sent);
		k_sleep(CONFIRM_POST_RETRY);
	}

	LOG_ERR("Image not confirmed; it will be reverted on next reboot");
}
#endif /* CONFIRM_IMAGE_AFTER_MEMFAULT_UPLOAD */


int main(void)
{
	LOG_INF("SoftSIM sample started, firmware %s", fw_version());

#ifndef CONFIG_SOFTSIM_AUTO_INIT
	/* Without auto-init the module's SYS_INIT is compiled out, so bring SoftSIM
	 * up here -- before nrf_softsim_check_provisioned(), which needs the
	 * filesystem this initializes. */
	if (nrf_softsim_init()) {
		LOG_ERR("Failed to initialize SoftSIM.");
		return -1;
	}
#endif

	if (!nrf_softsim_check_provisioned()) {
		if (provision_softsim_from_serial() != 0) {
			return -1;
		}
	}

	int32_t err = nrf_modem_lib_init();
	if (err) {
		LOG_ERR("Failed to initialize modem library, error: %d", err);
	}

#ifndef CONFIG_SOFTSIM_AUTO_INIT
	/* The module's NRF_MODEM_LIB_ON_INIT hook is compiled out too, so select the
	 * software SIM here. Runtime SIM selection lives at this point: send this
	 * only when a profile is provisioned, and the device falls back to a
	 * physical SIM otherwise. */
	if (nrf_modem_at_printf("AT%%CSUS=2")) {
		LOG_ERR("Failed to select software SIM.");
	}
#endif

#ifdef CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION
	/* Modem is now initialised; if a profile was just provisioned (static or
	 * serial), wipe modem NVM and reboot so it comes up clean with the new SIM. */
	if (!err && nrf_softsim_just_provisioned()) {
		nrf_softsim_modem_factory_reset();
		drain_logs_and_reboot();
	}
#endif /* CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION */

	work_init();

	modem_connect();

	LOG_INF("Waiting for LTE connect event.");
	do {
	} while (k_sem_take(&lte_connected, K_SECONDS(10)));

	LOG_INF("LTE connected!");
#if defined(CONFIRM_IMAGE_AFTER_MEMFAULT_UPLOAD)
	confirm_image_after_memfault_upload();
#endif
	err = server_init();
	if (err) {
		LOG_ERR("Not able to initialize UDP server connection");
		return -1;
	}

	err = server_connect();
	if (err) {
		LOG_ERR("Not able to connect to UDP server");
		return -1;
	}

	k_work_schedule(&server_transmission_work, K_NO_WAIT);
}
