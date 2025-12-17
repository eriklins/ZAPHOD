/*
 * ZAPHOD NFC Type 2 Tag support
 *
 * Minimal wrapper around Nordic's nrfxlib NFC T2T library to expose a
 * simple text NDEF payload that can be configured via AT commands.
 *
 * This implementation intentionally supports a single TEXT record
 * (language "en") to keep RAM/flash usage small.
 */

#include "at_nfc.h"

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <nrfx.h>

/* Nordic nrfxlib NFC header. This comes from the external nrfxlib module
 * (e.g. from an nRF Connect SDK installation), and is only required when
 * CONFIG_ZAPHOD_NFC_T2T and CONFIG_NFC_T2T_NRFXLIB are enabled.
 */
#include <nfc_t2t_lib.h>

/* Maximum length of the text payload (in bytes, not counting the
 * terminating NUL we keep internally).
 */
#define AT_NFC_MAX_TEXT_LEN 128

/* Buffer used to hold the encoded NFC NDEF message. */
#define AT_NFC_NDEF_BUF_SIZE 256

static char at_nfc_text[AT_NFC_MAX_TEXT_LEN + 1];
static bool at_nfc_has_text;

static uint8_t at_nfc_ndef_buf[AT_NFC_NDEF_BUF_SIZE];
static uint32_t at_nfc_ndef_len;
static bool at_nfc_payload_valid;
static bool at_nfc_started;

/* Fixed language code "en" for the text record. */
static const uint8_t at_nfc_lang_en[] = { 'e', 'n' };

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
		printk("NFC: FIELD_ON, payload_len=%u\n", (unsigned int)at_nfc_ndef_len);
		break;
	case NFC_T2T_EVENT_FIELD_OFF:
		printk("NFC: FIELD_OFF\n");
		break;
	case NFC_T2T_EVENT_DATA_READ:
		printk("NFC: DATA_READ, data_len=%u\n", (unsigned int)data_length);
		break;
	case NFC_T2T_EVENT_STOPPED:
		printk("NFC: STOPPED\n");
		break;
	case NFC_T2T_EVENT_NONE:
	default:
		printk("NFC: EVENT %d\n", (int)event);
		break;
	}
}

/* Encode the current text payload into a single-record NDEF message
 * containing a well-known TEXT record ("T" type, UTF-8, lang="en").
 * This avoids pulling in the full NDEF helper stack from NCS.
 */
static int at_nfc_encode(uint8_t *buffer, uint32_t *len)
{
	size_t text_len;
	size_t payload_len;
	size_t needed;
	size_t offset = 0U;
	size_t copy_len;

	if (!at_nfc_has_text) {
		return -EINVAL;
	}

	text_len = strlen(at_nfc_text);
	if (text_len == 0U) {
		return -EINVAL;
	}

	/* Short-record TEXT payload:
	 *  status byte + lang("en") + text
	 */
	payload_len = 1U + sizeof(at_nfc_lang_en) + text_len;

	/* Short record uses 1-byte payload length, cap if needed (shouldn't
	 * happen with our AT_NFC_MAX_TEXT_LEN).
	 */
	if (payload_len > 255U) {
		payload_len = 255U;
	}

	/* Header(1) + TYPE_LENGTH(1) + PAYLOAD_LENGTH(1) + TYPE(1) + payload */
	needed = 4U + payload_len;
	if (*len < needed) {
		return -ENOSPC;
	}

	/* NDEF record header:
	 * MB=1, ME=1, CF=0, SR=1, IL=0, TNF=0x01 (well-known type)
	 * => 0xD1
	 */
	buffer[offset++] = 0xD1;
	/* TYPE_LENGTH = 1 ("T") */
	buffer[offset++] = 0x01;
	/* PAYLOAD_LENGTH */
	buffer[offset++] = (uint8_t)payload_len;
	/* TYPE = 'T' */
	buffer[offset++] = 'T';

	/* Status byte: UTF-8 (bit 7 = 0), lang length in bits[0..5]. */
	buffer[offset++] = (uint8_t)sizeof(at_nfc_lang_en);

	/* Language code "en". */
	memcpy(&buffer[offset], at_nfc_lang_en, sizeof(at_nfc_lang_en));
	offset += sizeof(at_nfc_lang_en);

	/* Copy as much text as fits into remaining payload bytes. */
	copy_len = payload_len - 1U - sizeof(at_nfc_lang_en);
	if (copy_len > text_len) {
		copy_len = text_len;
	}
	memcpy(&buffer[offset], at_nfc_text, copy_len);
	offset += copy_len;

	*len = (uint32_t)offset;
	return 0;
}

int at_nfc_init(void)
{
	int err;

	at_nfc_text[0] = '\0';
	at_nfc_has_text = false;
	at_nfc_payload_valid = false;
	at_nfc_started = false;
	at_nfc_ndef_len = 0U;

	err = nfc_t2t_setup(at_nfc_callback, NULL);
	if ((err != 0) && (err != (int)NRFX_SUCCESS)) {
		printk("NFC: nfc_t2t_setup() failed, err=0x%08x\n", (unsigned int)err);
		return err;
	}

	printk("NFC: init done (rc=0x%08x)\n", (unsigned int)err);
	return 0;
}

int at_nfc_set_text(const char *text, size_t len)
{
	size_t copy_len;

	if (text == NULL || len == 0U) {
		return -EINVAL;
	}

	if (len > AT_NFC_MAX_TEXT_LEN) {
		copy_len = AT_NFC_MAX_TEXT_LEN;
	} else {
		copy_len = len;
	}

	memcpy(at_nfc_text, text, copy_len);
	at_nfc_text[copy_len] = '\0';

	at_nfc_has_text = true;
	at_nfc_payload_valid = false;

	return 0;
}

int at_nfc_clear(void)
{
	at_nfc_text[0] = '\0';
	at_nfc_has_text = false;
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


