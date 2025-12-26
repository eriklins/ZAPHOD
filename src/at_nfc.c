/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * NFC Type 2 Tag implementation
 *
 * Minimal wrapper around Nordic's nrfxlib NFC T2T library to expose a
 * simple NDEF payload that can be configured via AT commands.
 *
 * This implementation intentionally supports a small, fixed number of
 * short NDEF records (TEXT and URI) to keep RAM/flash usage small.
 *
 * MIT License
 *
 * Copyright (c) 2025 Erik Lins
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "at_nfc.h"

#include <string.h>
#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <nrfx.h>

/* Nordic nrfxlib NFC header. This comes from the external nrfxlib module
 * (e.g. from an nRF Connect SDK installation), and is only required when
 * CONFIG_ZAPHOD_NFC_T2T and CONFIG_NFC_T2T_NRFXLIB are enabled.
 */
#include <nfc_t2t_lib.h>

/* Maximum length of a single record payload string (in bytes, not counting
 * the terminating NUL we keep internally).
 */
#define AT_NFC_MAX_TEXT_LEN 128

/* Buffer used to hold the encoded NFC NDEF message. */
#define AT_NFC_NDEF_BUF_SIZE 256

/* Maximum number of NDEF records we support in one message. Keeping this
 * small avoids excessive RAM usage and simplifies encoding logic.
 */
#define AT_NFC_MAX_RECORDS 4

struct at_nfc_record {
	enum at_nfc_rec_type type;
	char data[AT_NFC_MAX_TEXT_LEN + 1];
	size_t len;
	char lang[3]; /* Two-character language code + NUL (TEXT only) */
	bool in_use;
};

static struct at_nfc_record at_nfc_records[AT_NFC_MAX_RECORDS];
static uint8_t at_nfc_record_count;

static uint8_t at_nfc_ndef_buf[AT_NFC_NDEF_BUF_SIZE];
static uint32_t at_nfc_ndef_len;
static bool at_nfc_payload_valid;
static bool at_nfc_started;

/* Fixed language code "en" for TEXT records. */
static const uint8_t at_nfc_lang_en[] = { 'e', 'n' };

/* Cached flag: whether to emit NFC events over the AT UART based on
 * the ATS setting "nfc_event" (y/n). Default is false.
 */
static bool at_nfc_event_enabled;

static void at_nfc_reset_records(void)
{
	for (size_t i = 0; i < AT_NFC_MAX_RECORDS; i++) {
		at_nfc_records[i].type = AT_NFC_REC_TYPE_TEXT;
		at_nfc_records[i].data[0] = '\0';
		at_nfc_records[i].len = 0U;
		at_nfc_records[i].lang[0] = 'e';
		at_nfc_records[i].lang[1] = 'n';
		at_nfc_records[i].lang[2] = '\0';
		at_nfc_records[i].in_use = false;
	}
	at_nfc_record_count = 0U;
}

static void at_nfc_callback(void *context,
			    nfc_t2t_event_t event,
			    const uint8_t *data,
			    size_t data_length)
{
	ARG_UNUSED(context);
	ARG_UNUSED(data);
	ARG_UNUSED(data_length);

	switch (event) {
	case NFC_T2T_EVENT_FIELD_ON:
		if (at_nfc_event_enabled) {
			extern void at_uart_send_line(const char *line);
			at_uart_send_line("NFC FIELD_ON");
		}
		break;
	case NFC_T2T_EVENT_FIELD_OFF:
		if (at_nfc_event_enabled) {
			extern void at_uart_send_line(const char *line);
			at_uart_send_line("NFC FIELD_OFF");
		}
		break;
	case NFC_T2T_EVENT_DATA_READ:
		if (at_nfc_event_enabled) {
			extern void at_uart_send_line(const char *line);
			at_uart_send_line("NFC DATA_READ");
		}
		break;
	case NFC_T2T_EVENT_STOPPED:
		if (at_nfc_event_enabled) {
			extern void at_uart_send_line(const char *line);
			at_uart_send_line("NFC STOPPED");
		}
		break;
	case NFC_T2T_EVENT_NONE:
	default:
		break;
	}
}

/* Encode the current record table into an NDEF message containing one or
 * more short well-known records (TEXT "T" or URI "U").
 *
 * This avoids pulling in the full NDEF helper stack from NCS.
 */
static int at_nfc_encode(uint8_t *buffer, uint32_t *len)
{
	size_t offset = 0U;
	size_t record_total = 0U;

	if (buffer == NULL || len == NULL) {
		return -EINVAL;
	}

	/* Count how many records are active. */
	for (size_t i = 0; i < AT_NFC_MAX_RECORDS; i++) {
		if (at_nfc_records[i].in_use) {
			record_total++;
		}
	}

	if (record_total == 0U) {
		return -EINVAL;
	}

	size_t emitted = 0U;

	for (size_t i = 0; i < AT_NFC_MAX_RECORDS; i++) {
		struct at_nfc_record *rec = &at_nfc_records[i];
		size_t payload_len;
		size_t needed;
		size_t copy_len;
		bool is_first;
		bool is_last;
		uint8_t header;

		if (!rec->in_use) {
			continue;
		}

		/* Compute payload length for this record. */
		switch (rec->type) {
		case AT_NFC_REC_TYPE_TEXT:
			/* Short-record TEXT payload:
			 * status byte + lang("en") + text
			 */
			payload_len = 1U + sizeof(at_nfc_lang_en) + rec->len;
			break;
		case AT_NFC_REC_TYPE_URI:
			/* Short-record URI payload:
			 * prefix code + URI string
			 */
			payload_len = 1U + rec->len;
			break;
		default:
			return -EINVAL;
		}

		/* Short record uses 1-byte payload length, cap if needed. */
		if (payload_len > 255U) {
			payload_len = 255U;
		}

		/* Header(1) + TYPE_LENGTH(1) + PAYLOAD_LENGTH(1) + TYPE(1) + payload */
		needed = 4U + payload_len;
		if (*len < offset + needed) {
			return -ENOSPC;
		}

		is_first = (emitted == 0U);
		is_last = (emitted + 1U == record_total);

		/* NDEF record header:
		 * MB/ME bits depend on first/last record, SR=1, TNF=0x01 (well-known type).
		 *
		 * First+only: 0xD1 (MB=1, ME=1)
		 * First:      0x91 (MB=1, ME=0)
		 * Middle:     0x11 (MB=0, ME=0)
		 * Last:       0x51 (MB=0, ME=1)
		 */
		if (is_first && is_last) {
			header = 0xD1;
		} else if (is_first) {
			header = 0x91;
		} else if (is_last) {
			header = 0x51;
		} else {
			header = 0x11;
		}

		buffer[offset++] = header;
		/* TYPE_LENGTH = 1 ("T" or "U") */
		buffer[offset++] = 0x01;
		/* PAYLOAD_LENGTH */
		buffer[offset++] = (uint8_t)payload_len;

		if (rec->type == AT_NFC_REC_TYPE_TEXT) {
			/* TYPE = 'T' */
			buffer[offset++] = 'T';

			/* Status byte: UTF-8 (bit 7 = 0), lang length (2). */
			buffer[offset++] = 2U;

			/* Language code from record (2 chars). */
			memcpy(&buffer[offset], rec->lang, 2U);
			offset += 2U;

			/* Copy as much text as fits into remaining payload bytes. */
			copy_len = payload_len - 1U - 2U;
			if (copy_len > rec->len) {
				copy_len = rec->len;
			}
			memcpy(&buffer[offset], rec->data, copy_len);
			offset += copy_len;
		} else {
			/* URI record */
			/* TYPE = 'U' */
			buffer[offset++] = 'U';

			/* Prefix code: 0x00 = no prefix compression, full URI in data. */
			buffer[offset++] = 0x00;

			/* Copy as much URI text as fits into remaining payload bytes. */
			copy_len = payload_len - 1U;
			if (copy_len > rec->len) {
				copy_len = rec->len;
			}
			memcpy(&buffer[offset], rec->data, copy_len);
			offset += copy_len;
		}

		emitted++;
	}

	*len = (uint32_t)offset;
	return 0;
}

int at_nfc_init(void)
{
	int err;

	at_nfc_reset_records();
	at_nfc_event_enabled = false;
	at_nfc_payload_valid = false;
	at_nfc_started = false;
	at_nfc_ndef_len = 0U;

	err = nfc_t2t_setup(at_nfc_callback, NULL);
	if ((err != 0) && (err != (int)NRFX_SUCCESS)) {
		printk("NFC: nfc_t2t_setup() failed, err=0x%08x\n", (unsigned int)err);
		return err;
	}

	return 0;
}

void at_nfc_apply_event_setting(void)
{
	char nfc_event_str[2];

	at_nfc_event_enabled = false;

	/* Lazy link-time dependency on settings API. */
	extern int at_settings_get_string(const char *name, char *buffer, size_t buffer_len);

	int ret = at_settings_get_string("nfc_event", nfc_event_str, sizeof(nfc_event_str));

	if (ret >= 0) {
		if (nfc_event_str[0] == 'y' || nfc_event_str[0] == 'Y') {
			at_nfc_event_enabled = true;
		}
	}
}

int at_nfc_set_text(const char *text, size_t len)
{
	int idx;

	/* Legacy helper: reset to a single TEXT record. */
	at_nfc_reset_records();

	return at_nfc_add_record(AT_NFC_REC_TYPE_TEXT, text, len, NULL, 0, &idx);
}

int at_nfc_add_record(enum at_nfc_rec_type type,
		      const char *data,
		      size_t len,
		      const char *lang,
		      size_t lang_len,
		      int *out_idx)
{
	size_t copy_len;
	size_t idx;

	if (data == NULL || len == 0U) {
		return -EINVAL;
	}

	/* Find first free slot. */
	for (idx = 0; idx < AT_NFC_MAX_RECORDS; idx++) {
		if (!at_nfc_records[idx].in_use) {
			break;
		}
	}

	if (idx >= AT_NFC_MAX_RECORDS) {
		return -ENOSPC;
	}

	if (len > AT_NFC_MAX_TEXT_LEN) {
		copy_len = AT_NFC_MAX_TEXT_LEN;
	} else {
		copy_len = len;
	}

	at_nfc_records[idx].type = type;
	memcpy(at_nfc_records[idx].data, data, copy_len);
	at_nfc_records[idx].data[copy_len] = '\0';
	at_nfc_records[idx].len = copy_len;

	/* For TEXT records, install language code if provided; otherwise
	 * stick with the default "en". For URI records, lang is ignored.
	 */
	if (type == AT_NFC_REC_TYPE_TEXT && lang != NULL && lang_len == 2U) {
		at_nfc_records[idx].lang[0] = lang[0];
		at_nfc_records[idx].lang[1] = lang[1];
		at_nfc_records[idx].lang[2] = '\0';
	}

	at_nfc_records[idx].in_use = true;

	if (idx + 1U > at_nfc_record_count) {
		at_nfc_record_count = (uint8_t)(idx + 1U);
	}

	/* Any change invalidates the registered payload. */
	at_nfc_payload_valid = false;

	if (out_idx != NULL) {
		*out_idx = (int)idx;
	}

	return 0;
}

int at_nfc_change_record(int idx,
			 int has_type,
			 enum at_nfc_rec_type type,
			 const char *data,
			 size_t len)
{
	size_t copy_len;
	struct at_nfc_record *rec;

	if (data == NULL || len == 0U) {
		return -EINVAL;
	}

	if (idx < 0 || idx >= AT_NFC_MAX_RECORDS) {
		return -EINVAL;
	}

	rec = &at_nfc_records[idx];
	if (!rec->in_use) {
		return -ENOENT;
	}

	if (has_type) {
		rec->type = type;
	}

	if (len > AT_NFC_MAX_TEXT_LEN) {
		copy_len = AT_NFC_MAX_TEXT_LEN;
	} else {
		copy_len = len;
	}

	memcpy(rec->data, data, copy_len);
	rec->data[copy_len] = '\0';
	rec->len = copy_len;

	/* Any change invalidates the registered payload. */
	at_nfc_payload_valid = false;

	return 0;
}

int at_nfc_clear(void)
{
	at_nfc_reset_records();
	at_nfc_payload_valid = false;
	at_nfc_ndef_len = 0U;

	return 0;
}

int at_nfc_register_payload(void)
{
	int err;
	uint32_t len = AT_NFC_NDEF_BUF_SIZE;

	err = at_nfc_encode(at_nfc_ndef_buf, &len);
	if (err != 0) {
		printk("NFC: encode failed, err=%d\n", err);
		return err;
	}

	err = nfc_t2t_payload_set(at_nfc_ndef_buf, len);
	if ((err != 0) && (err != (int)NRFX_SUCCESS)) {
		printk("NFC: nfc_t2t_payload_set() failed, err=0x%08x\n", (unsigned int)err);
		return err;
	}

	at_nfc_ndef_len = len;
	at_nfc_payload_valid = true;

	printk("NFC: payload registered, len=%u\n", (unsigned int)len);

	return 0;
}

int at_nfc_start(void)
{
	int err;

	if (!at_nfc_payload_valid) {
		err = at_nfc_register_payload();
		if (err != 0) {
			printk("NFC: start failed, register_payload err=%d\n", err);
			return err;
		}
	}

	err = nfc_t2t_emulation_start();
	if ((err != 0) && (err != (int)NRFX_SUCCESS)) {
		printk("NFC: nfc_t2t_emulation_start() failed, err=0x%08x\n", (unsigned int)err);
		return err;
	}

	at_nfc_started = true;
	printk("NFC: emulation started\n");
	return 0;
}

int at_nfc_stop(void)
{
	int err;

	/* Some nrfxlib versions provide nfc_t2t_emulation_stop(). If not
	 * available, this call can be removed and the function can just
	 * return 0.
	 */
	err = nfc_t2t_emulation_stop();
	if ((err != 0) && (err != (int)NRFX_SUCCESS)) {
		printk("NFC: nfc_t2t_emulation_stop() failed, err=0x%08x\n", (unsigned int)err);
		return err;
	}

	at_nfc_started = false;
	printk("NFC: emulation stopped\n");
	return 0;
}


