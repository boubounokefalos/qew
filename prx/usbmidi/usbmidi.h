/* usbmidi: the PSP as a USB-MIDI device (shared by the kernel PRX and the EBOOT).
 *
 * The EBOOT calls the PRX's functions through kubridge (kuKernelCall), finding
 * them with sctrlHENFindFunction(UM_MODULE, UM_LIB, nid). NID = the first 4
 * bytes of SHA-1(name), little-endian, as PSP_EXPORT_FUNC_HASH makes them. */
#ifndef USBMIDI_H
#define USBMIDI_H

#define UM_MODULE "QewMidi"
#define UM_LIB "QewMidi"
#define UM_DRIVER "QewMidiDriver"
#define UM_PID 0x01CD /* with Sony's vendor ID 054C (XLT's sync is 01CB) */

#define UM_NID_STATUS 0xF4FCA639u
#define UM_NID_SEND 0x3DACEB28u
#define UM_NID_RECV 0xEC2F2520u
#define UM_NID_BUTTONS 0x30DFC0AEu

typedef struct {
    int registered; /* sceUsbbdRegister's result */
    int speed;      /* 0 = not attached (no configuration set) */
    int attaches;
    unsigned sent, send_err, recv, recv_err;
    unsigned last_rx; /* last USB-MIDI packet from the PC (4 bytes, little-endian) */
    int ctl_count;
} UmStatus;

#endif
