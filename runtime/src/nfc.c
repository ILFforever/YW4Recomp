/* nn::nfc, native: there is no NFC reader (issue #52).
 *
 * The Yo-kai Pad's Ark Scan reads the Ark toys over NFC. Its reader thread (NfcThreadNX, CNfcTagAccessor's
 * main+0x959610, the only caller of nn::nfc) starts the library when the page opens; the sdk's Initialize opens
 * the nfc:user system service, which we don't have, and the run stopped there (exit code 3).
 *
 * Now the library starts and lists no reader, with the result the game itself uses for "no device" (0x807f). Its
 * accessor turns that into error kind 0xb, and the page (yw::CMenuNfc, state 0x16) shows the game's own message
 * and can be closed. The calls that need a reader fail the same way, should the page try again.
 * A virtual Ark (README, "planned") would start here: ListDevices, StartDetection, GetTagInfo and
 * SendCommandByPassThrough (the tag's pages).
 */
#include <stdio.h>

#include "hle.h"
#include "kernel.h"
#include "yw4load.h"

#define R_OK 0u
#define R_NFC_NO_DEVICE (127u | (64u << 9)) /* 0x807f */

void yw4_nfc_Initialize(CPUState *c) {
    fprintf(stderr, "yw4: nfc: Ark Scan opened: no NFC reader, the page says it isn't supported\n");
    c->x[0] = R_OK;
}

void yw4_nfc_Finalize(CPUState *c) { c->x[0] = R_OK; }

/* AttachAvailabilityChangeEvent(os::SystemEventType *): the game clears, polls and destroys it, so it is a real
 * event, one that is never signalled. The handle isn't the SystemEventType's to close, so one serves every visit. */
void yw4_nfc_AttachAvailabilityChangeEvent(CPUState *c) {
    static KEvent *event;
    static uint32_t handle;
    yw4_kernel_lock();
    if (!event) {
        event = yw4_event_new(&handle);
        event->host_signalled = 1;
    }
    yw4_kernel_unlock();
    uint64_t lr = c->x[30];
    c->x[1] = handle, c->x[2] = 0, c->x[3] = 1; /* x0 is already the event; auto clear */
    yw4_resolve(yw4_guest_symbol("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"))(c);
    c->x[30] = lr;
    c->x[0] = R_OK;
}

/* ListDevices(DeviceHandle *, int *count, int max) */
void yw4_nfc_ListDevices(CPUState *c) {
    *(int32_t *)GPTR(c->x[1]) = 0;
    c->x[0] = R_NFC_NO_DEVICE;
}

/* every call on a DeviceHandle: there is none */
void yw4_nfc_no_device(CPUState *c) { c->x[0] = R_NFC_NO_DEVICE; }
