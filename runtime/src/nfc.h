/* The virtual Ark (nfc.c): Ark Scan reads the Ark toys over NFC; here the overlay's Virtual Ark page holds one to the
 * reader instead. The Arks to choose from: arks.h. */
#ifndef YW4_NFC_H
#define YW4_NFC_H

#include <stdint.h>

/* 1 while Ark Scan waits for an Ark (any thread). */
int nfc_ark_waiting(void);
/* Holds the Ark with this number (arks.h) to the reader: 1 taken, 0 when Ark Scan isn't waiting. The game then does
 * what it does with a toy: its own limits, prizes and autosave. */
int nfc_ark_send(uint32_t number);
/* A number for this time Ark Scan is open, another one each time; 0: it's closed. */
uint32_t nfc_ark_scan_visit(void);
/* Changes when nfc_ark_waiting does (the overlay draws again then). */
uint32_t nfc_changes(void);

#endif
