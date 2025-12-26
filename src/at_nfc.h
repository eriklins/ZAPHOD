/*
 * ZAPHOD — Zephyr AT Protocol for Host-to-Radio Operations & Devices
 *
 * NFC Type 2 Tag API header
 *
 * Lightweight wrapper around Nordic's nrfxlib NFC T2T library to expose
 * a small API that can be driven from AT commands.
 *
 * This is only built when CONFIG_ZAPHOD_NFC_T2T=y and the underlying
 * NFC T2T/ndef options are enabled.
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

#ifndef AT_NFC_H__
#define AT_NFC_H__

#include <stddef.h>

int at_nfc_init(void);

/* NFC record types supported by ZAPHOD. */
enum at_nfc_rec_type {
	AT_NFC_REC_TYPE_TEXT = 0,
	AT_NFC_REC_TYPE_URI  = 1,
};

/* Backwards-compatible helper: clear any existing records and install
 * a single TEXT record. Kept for compatibility with older code paths,
 * but new code should prefer at_nfc_add_record()/at_nfc_change_record().
 */
int at_nfc_set_text(const char *text, size_t len);

/* Append a new NFC record of the given type. The payload string is copied
 * into an internal buffer and truncated if needed. For TEXT records, an
 * optional 2-character language code can be provided via lang/lang_len;
 * if lang is NULL or lang_len != 2, the default "en" is used. For URI
 * records, the lang parameters are ignored. On success, *out_idx receives
 * the 0-based index of the added record (if out_idx is non-NULL).
 */
int at_nfc_add_record(enum at_nfc_rec_type type,
		      const char *data,
		      size_t len,
		      const char *lang,
		      size_t lang_len,
		      int *out_idx);

/* Modify an existing NFC record by index. If has_type is non-zero, the
 * record type is updated to 'type'; otherwise the existing type is kept.
 * The payload is always replaced with the provided data (truncated if
 * needed). Returns 0 on success or a negative errno-style value.
 */
int at_nfc_change_record(int idx,
			 int has_type,
			 enum at_nfc_rec_type type,
			 const char *data,
			 size_t len);

/* Clear all current records (no NDEF records). */
int at_nfc_clear(void);

/* Encode and register the current payload with the NFC T2T library. */
int at_nfc_register_payload(void);

/* Start/stop NFC Type 2 Tag emulation. */
int at_nfc_start(void);
int at_nfc_stop(void);

/* Apply nfc_event setting from ATS configuration (enable/disable NFC
 * field/data events on the AT UART).
 */
void at_nfc_apply_event_setting(void);

#endif /* AT_NFC_H__ */


