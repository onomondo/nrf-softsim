/*
 * SPDX-FileCopyrightText: Copyright (c) 2023-2026 Onomondo ApS
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <autoconf.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ss_crypto.h"
#include "ss_heap.h"
#include <nrf_softsim.h>
#include <nrf_modem_at.h>
#include <nrf_modem_softsim.h>
#include <modem/nrf_modem_lib.h>
#include <onomondo/softsim/softsim.h>
#include <onomondo/softsim/utils.h>
#include <onomondo/softsim/fs.h>
#include <onomondo/softsim/mem.h>
#include <onomondo/utils/ss_profile.h>

/* Logging */
LOG_MODULE_REGISTER(softsim, CONFIG_SOFTSIM_NRF_LOG_LEVEL);

/* SoftSIM memory configuration */
K_THREAD_STACK_DEFINE(softsim_stack_area, CONFIG_SOFTSIM_STACK_SIZE);

#define SIM_HAL_MAX_LE 260

/* Forward declarations */
int port_provision(struct ss_profile *profile);
static void softsim_req_task(struct k_work *item);
static void nrf_modem_softsim_req_handler(enum nrf_modem_softsim_cmd req, uint16_t req_id,
					  void *data, uint16_t data_len);

static struct k_work_q softsim_work_q;
static K_FIFO_DEFINE(softsim_req_fifo);
static K_WORK_DEFINE(softsim_req_work, softsim_req_task);
/* Serializes the filesystem and the UICC context between the worker and the API */
static K_MUTEX_DEFINE(softsim_lock);
static uint8_t softsim_buffer_out[SIM_HAL_MAX_LE];

#ifdef CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION
static bool just_provisioned;
#endif /* CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION */

/* SoftSIM handle */
struct ss_context *ctx = NULL;

struct payload_t {
	void *data;
	uint16_t data_len;
};

struct softsim_req_node {
	void *fifo_reserved;
	enum nrf_modem_softsim_cmd req;
	uint16_t req_id;
	struct payload_t payload;
};

/**
 * @brief Initialize the Onomondo SoftSIM.
 */
int nrf_softsim_init(void)
{
	/* Init the filesystem here?
	 * Pro: pretty smooth :) -> no need to init and deinit more than needed..
	 * Con: IF someone actively de-init with the intent of freeing resources,
	 * there will be *some* wasted memory.. Actual memory held isn't too much
	 * though Pro: With no explicit de-init we protect the flash from excessive
	 * writes Con: EF_LOCI might not be committed to flash on actual power off...
	 *
	 * Maybe just call fs_commit() or so on de-init.?
	 */
	int rc = ss_init_fs();

#ifdef CONFIG_SOFTSIM_STATIC_PROFILE_ENABLE
#pragma message "Using static profile. Only for development!"
	size_t profile_len = strlen(CONFIG_SOFTSIM_STATIC_PROFILE);

	if (!nrf_softsim_check_provisioned()) {
		LOG_INF("Provisioning static profile");
		nrf_softsim_provision((uint8_t *)CONFIG_SOFTSIM_STATIC_PROFILE, profile_len);
	}
#endif

	if (rc) {
		LOG_ERR("FS failed to init..");
		return -1;
	}

	if (nrf_modem_softsim_req_handler_set(nrf_modem_softsim_req_handler)) {
		LOG_ERR("SoftSIM fatal error: Virtual Identity And Global Roaming Aborted");
		return -1;
	}

	const struct k_work_queue_config cfg = {.name = "softsim_wq"};

	k_work_queue_init(&softsim_work_q);

	k_work_queue_start(&softsim_work_q, softsim_stack_area,
			   K_THREAD_STACK_SIZEOF(softsim_stack_area),
			   CONFIG_SOFTSIM_THREAD_PRIORITY, &cfg);

	ctx = ss_new_ctx(); /* TODO: consider dropping this call here */

	LOG_INF("SoftSIM initialized");
	return 0;
}

/* True if the first len bytes of p are all zero. Used to detect profile fields
 * the parser left unset because their TLV tag was absent from the input. */
static bool is_all_zero(const uint8_t *p, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (p[i] != 0) {
			return false;
		}
	}
	return true;
}

/* See in nrf_softsim.h */
int nrf_softsim_provision(uint8_t *profile_r, size_t len)
{
	/* The parser's loop bound underflows below 4 bytes, and it validates against a
	 * uint16_t length, so anything above UINT16_MAX would be truncated. */
	if (len < 4 || len > UINT16_MAX) {
		LOG_ERR("SoftSIM profile length invalid: %zu bytes", len);
		return -1;
	}

	struct ss_profile profile = {0};
	uint8_t decode_err =
		ss_profile_from_string((uint16_t)len, (const char *)profile_r, &profile);
	if (decode_err != 0) {
		/* 18 and 19 are the CRC32 record errors -- see ss_profile.h. */
		if (decode_err == 18 || decode_err == 19) {
			LOG_ERR("SoftSIM profile failed its CRC32 check (err %u)", decode_err);
		} else {
			LOG_ERR("SoftSIM profile decode failed (err %u)", decode_err);
		}
		return -1;
	}

	/* Reject a profile missing any field provisioning consumes: IMSI, ICCID, KI,
	 * OPc, KIC, KID. Checked on the hex-ASCII fields the parser fills, not on the
	 * decoded keys: a legitimately zero-valued key is '0' characters, not NUL --
	 * the GSMA TS.48 test profile has exactly that for OPc. */
	if (is_all_zero(profile._3F00_7ff0_6f07, IMSI_LEN) ||                          /* IMSI */
	    is_all_zero(profile._3F00_2FE2, ICCID_LEN) ||                              /* ICCID */
	    is_all_zero(&profile._3F00_A001[0], KEY_SIZE) ||                           /* KI */
	    is_all_zero(&profile._3F00_A001[KEY_SIZE], KEY_SIZE) ||                    /* OPc */
	    is_all_zero(&profile._3F00_A004[A004_HEADER_SIZE], KEY_SIZE) ||            /* KIC */
	    is_all_zero(&profile._3F00_A004[A004_HEADER_SIZE + KEY_SIZE], KEY_SIZE)) { /* KID */
		LOG_ERR("SoftSIM profile missing required field(s)");
		ss_profile_wipe(&profile);
		return -1;
	}

	k_mutex_lock(&softsim_lock, K_FOREVER);

	/* A suspended session would resume with the old profile's cached files */
	if (ss_is_suspended(ctx)) {
		ss_free_ctx(ctx);
		ctx = NULL;
		if (ss_deinit_fs()) {
			k_mutex_unlock(&softsim_lock);
			ss_profile_wipe(&profile);
			LOG_ERR("SoftSIM failed to end the suspended session");
			return -1;
		}
	}

	/* Import to psa_crypto */
	if (ss_utils_setup_key(AES_KEY_SIZE, profile.k, KEY_ID_KI) ||
	    ss_utils_setup_key(AES_KEY_SIZE, profile.kic, KEY_ID_KIC) ||
	    ss_utils_setup_key(AES_KEY_SIZE, profile.kid, KEY_ID_KID)) {
		k_mutex_unlock(&softsim_lock);
		LOG_ERR("SoftSIM failed to import keys into the PSA key store");
		ss_profile_wipe(&profile);
		return -1;
	}
	LOG_INF("SoftSIM keys imported into the PSA key store");

	int status = port_provision(&profile);
	k_mutex_unlock(&softsim_lock);

	/* The decoded profile holds K/KIC/KID; scrub it before the frame dies. */
	ss_profile_wipe(&profile);

	if (status != 0) {
		LOG_ERR("SoftSIM failed to update profile");
	} else {
		LOG_INF("SoftSIM fully provisioned");
#ifdef CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION
		just_provisioned = true;
#endif /* CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION */
	}

	return status;
}

/* See in nrf_softsim.h */
int nrf_softsim_check_provisioned(void)
{
	int ret;

	k_mutex_lock(&softsim_lock, K_FOREVER);
	/* Check first PSA key and also first NVS key. */
	ret = ss_utils_check_key_existence(KEY_ID_KI) && port_check_provisioned();
	k_mutex_unlock(&softsim_lock);

	return ret;
}

#ifdef CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION
/* See in nrf_softsim.h */
void nrf_softsim_modem_factory_reset(void)
{
	LOG_DBG("Performing modem factory reset...");
	/* Wipe modem NVM (carrier config, registration state, preferred networks)
	 * so it comes up clean with the new SIM identity. The modem library must be
	 * initialised first; the caller must reboot afterwards for it to take effect.
	 * XFACTORYRESET requires the modem to be offline, hence CFUN=4 first. */
	int err = nrf_modem_at_printf("AT+CFUN=4");
	if (err) {
		LOG_ERR("SoftSIM: failed to set modem offline (err %d)", err);
	}

	err = nrf_modem_at_printf("AT%%XFACTORYRESET=0");
	if (err) {
		LOG_ERR("SoftSIM: modem factory reset failed (err %d)", err);
	}
}

/* See in nrf_softsim.h */
bool nrf_softsim_just_provisioned(void)
{
	return just_provisioned;
}
#endif /* CONFIG_SOFTSIM_FACTORY_RESET_ON_PROVISION */

/* TODO: Evaluate if this is still needed */
__weak void nrf_modem_softsim_reset_handler(void)
{
	LOG_DBG("SoftSIM RESET");
}

static void softsim_req_task(struct k_work *item)
{
	int err;
	struct softsim_req_node *s_req;

	while ((s_req = k_fifo_get(&softsim_req_fifo, K_NO_WAIT))) {
		/* Captured before the node is freed: it names the command in the peak
		 * log and picks the post-processing below. */
		uint8_t ins = 0;

		k_mutex_lock(&softsim_lock, K_FOREVER);

		if (s_req->req == NRF_MODEM_SOFTSIM_APDU && s_req->payload.data &&
		    s_req->payload.data_len > 1) {
			ins = ((const uint8_t *)s_req->payload.data)[1];
		}

		switch (s_req->req) {
		case NRF_MODEM_SOFTSIM_INIT: {
			LOG_DBG("SoftSIM INIT REQ");
			if (!ctx) { /* Check needed since multiple INIT requests can be sent */
				ctx = ss_new_ctx();
				/* ss_is_suspended(NULL) is 0; ss_reset(NULL) crashes */
				if (!ctx) {
					LOG_ERR("SoftSIM context allocation failed");
					nrf_modem_softsim_err(s_req->req, s_req->req_id);
					break;
				}
			}

			if (!ss_is_suspended(ctx)) {
				ss_reset(ctx);
				ss_init_fs();
			}

			int atr_len = ss_atr(ctx, softsim_buffer_out, SIM_HAL_MAX_LE);

			err = nrf_modem_softsim_res(s_req->req, s_req->req_id, softsim_buffer_out,
						    atr_len);
			if (err) {
				LOG_ERR("SoftSIM INIT response failed with err: %d", err);
			}

			LOG_HEXDUMP_DBG(softsim_buffer_out, atr_len, "SoftSIM ATR");
			break;
		}
		case NRF_MODEM_SOFTSIM_APDU: {
			LOG_HEXDUMP_DBG(s_req->payload.data, s_req->payload.data_len,
					"SoftSIM APDU request");

			/* STATUS is the terminal's proactive poll: run the core's proactive
			 * tasks first, so this answer can announce a pending command. Each
			 * STATUS is one core poll cycle: the core gives a lost TERMINAL
			 * RESPONSE up after 30, about 15 min at the modem's 30 s cadence,
			 * longer once an idle modem stops polling. */
			if (ins == 0xF2) {
				ss_poll(ctx);
			}

			size_t req_len = s_req->payload.data_len;
			size_t rsp_len = ss_application_apdu_transact(
				ctx, softsim_buffer_out, SIM_HAL_MAX_LE, s_req->payload.data,
				&req_len);

			err = nrf_modem_softsim_res(s_req->req, s_req->req_id, softsim_buffer_out,
						    rsp_len);
			if (err) {
				LOG_ERR("SoftSIM APDU response failed with err: %d", err);
			}

			LOG_HEXDUMP_DBG(softsim_buffer_out, rsp_len, "SoftSIM APDU response");
			break;
		}
		case NRF_MODEM_SOFTSIM_DEINIT: {
			LOG_DBG("SoftSIM DEINIT REQ");

			if (ctx && !ss_is_suspended(ctx)) { /* Ignore if suspended. Then we just
							       keep the context around */
				ss_free_ctx(ctx);
				ctx = NULL;
				ss_deinit_fs(); /* Commit any cached changes to flash */
			} else {
				LOG_DBG("SoftSIM suspended. Keeping context.");
			}

			err = nrf_modem_softsim_res(s_req->req, s_req->req_id, NULL, 0);
			if (err) {
				LOG_ERR("SoftSIM DEINIT response failed with err: %d", err);
			}

			break;
		}
		case NRF_MODEM_SOFTSIM_RESET: {
			LOG_DBG("SoftSIM RESET");

			ss_reset(ctx);

			err = nrf_modem_softsim_res(s_req->req, s_req->req_id, NULL, 0);
			if (err) {
				LOG_ERR("SoftSIM RESET response failed with err: %d", err);
			}

			break;
		}
		default:
			/* Never leave the modem waiting on a req_id. */
			LOG_ERR("SoftSIM unknown request: %d", s_req->req);
			nrf_modem_softsim_err(s_req->req, s_req->req_id);
			break;
		}

		/* A session end (INIT, RESET, DEINIT) or an ENVELOPE may have changed
		 * files: commit them now, before a reset or power loss can undo them. */
		if (s_req->req != NRF_MODEM_SOFTSIM_APDU || ins == 0xC2) {
			port_commit_fs();
		}

		k_mutex_unlock(&softsim_lock);

		/* Free the payload data of the request node if allocated */
		if (s_req->payload.data) {
			nrf_modem_softsim_data_free(s_req->payload.data);
		}

		/* Free the request node */
		port_free(s_req);

		ss_heap_log_stats(ins);
	}
}

void nrf_modem_softsim_req_handler(enum nrf_modem_softsim_cmd req, uint16_t req_id, void *data,
				   uint16_t data_len)
{
	struct softsim_req_node *req_node = NULL;

	req_node = port_malloc(sizeof(struct softsim_req_node));

	if (!req_node) {
		LOG_ERR("SoftSIM req_node allocation failed");
		nrf_modem_softsim_err(req, req_id);
		return; /* Not good... */
	}

	req_node->payload.data = data;
	req_node->payload.data_len = data_len;
	req_node->req = req;
	req_node->req_id = req_id;

	k_fifo_put(&softsim_req_fifo, req_node);
	k_work_submit_to_queue(&softsim_work_q, &softsim_req_work);
}

#ifdef CONFIG_SOFTSIM_AUTO_INIT
SYS_INIT(nrf_softsim_init, APPLICATION, 0);

static void ss_on_modem_lib_init(int ret, void *ctx)
{
	int err;

	err = nrf_modem_at_printf("AT%%CSUS=2");
	if (err) {
		LOG_ERR("Failed to select software SIM.");
	}
}

NRF_MODEM_LIB_ON_INIT(sim_select_hook, ss_on_modem_lib_init, NULL);
#endif /* CONFIG_SOFTSIM_AUTO_INIT */
