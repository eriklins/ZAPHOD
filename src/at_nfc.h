/*
 * ZAPHOD NFC Type 2 Tag support
 *
 * Lightweight wrapper around Nordic's nrfxlib NFC T2T library to expose
 * a small API that can be driven from AT commands.
 *
 * This is only built when CONFIG_ZAPHOD_NFC_T2T=y and the underlying
 * NFC T2T/ndef options are enabled.
 */

#ifndef AT_NFC_H__
#define AT_NFC_H__

#include <stddef.h>

int at_nfc_init(void);

/* Set the current text payload for the NFC tag.
 * The string is copied into an internal buffer and truncated if needed.
 */
int at_nfc_set_text(const char *text, size_t len);

/* Clear the current payload (no NDEF records). */
int at_nfc_clear(void);

/* Encode and register the current payload with the NFC T2T library. */
int at_nfc_register_payload(void);

/* Start/stop NFC Type 2 Tag emulation. */
int at_nfc_start(void);
int at_nfc_stop(void);

#endif /* AT_NFC_H__ */


