/* usbmidi - the PSP as a class-compliant USB-MIDI device.
 *
 * The PC sees a standard MIDI controller (Linux snd-usb-audio; Windows and
 * macOS have built-in drivers too), so nothing runs on the PC: Mixxx only gets
 * a mapping file (mixxx/ in this repository).
 *
 * How the descriptors get out (found with probes 1 and 2 on an E1004,
 * 2026-11-26; the bus driver builds the configuration descriptor itself):
 *  - it sends ONE interface only, whatever the interface records say, but it
 *    keeps our bNumInterfaces and wTotalLength;
 *  - it copies "extra" bytes after an interface descriptor (pointer at +16,
 *    length at +20 of the SDK's padded interface slot) and after an endpoint
 *    descriptor (+8 / +12 of the 16-byte endpoint slot); a configuration's
 *    extra (the SDK's pad1) is NOT sent;
 *  - with no endpoints on its interface, the bulk endpoints stay dead.
 * So the bus driver's interface is MIDIStreaming (number 0, two bulk
 * endpoints, its class bytes as extra), and the AudioControl interface the MIDI
 * class needs (number 1) rides in the last endpoint's extra bytes.
 *
 * Bus driver structures and request flow as in XLT's xltsync (after PSPLINK's
 * usbhostfs, BSD licence, (c) 2006 James F and the pspdev contributors). */
#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <pspusb.h>
#include <pspusbbus.h>
#include <pspctrl.h>
#include <stddef.h>
#include <string.h>
int snprintf(char *buf, size_t n, const char *fmt, ...); /* SysclibForKernel */
#include "usbmidi.h"

PSP_MODULE_INFO(UM_MODULE, PSP_MODULE_KERNEL, 1, 1);

/* ------------------------------------------------------------------ log */

static char s_log[128];

static void log_line(const char *line)
{
    if (!s_log[0])
        return;
    SceUID fd = sceIoOpen(s_log, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0)
        return;
    sceIoWrite(fd, line, strlen(line));
    sceIoWrite(fd, "\n", 1);
    sceIoClose(fd);
}
#define LOG(...) do { char l_[256]; int n_ = snprintf(l_, sizeof(l_), "%u ", sceKernelGetSystemTimeLow() / 1000); \
                      snprintf(l_ + n_, sizeof(l_) - n_, __VA_ARGS__); log_line(l_); } while (0)

/* the USB controller reads/writes RAM itself: write back + drop the cache lines */
static void dcache_flush(const void *p, int n)
{
    unsigned a = (unsigned)p & ~63u, end = ((unsigned)p + n + 63) & ~63u;
    for (; a < end; a += 64)
        __asm__ volatile("cache 0x1B, 0(%0)" : : "r"(a) : "memory");
    __asm__ volatile("sync" : : : "memory");
}

/* ---------------------------------------------------------- descriptors */

#define EP_IN 0x81  /* PSP -> PC: the buttons */
#define EP_OUT 0x02 /* PC -> PSP: Mixxx's feedback (deck states, levels) */

/* Class-specific parts (USB Device Class Definition for MIDI Devices 1.0).
 * One embedded jack each way, wired to one external jack. */
#define MS_TOTAL (7 + 6 + 6 + 9 + 9 + (7 + 5) * 2) /* header, jacks, both endpoints + their CS parts */
static const unsigned char s_cs_ms[] = {
    7, 0x24, 0x01, 0x00, 0x01, MS_TOTAL & 0xFF, MS_TOTAL >> 8, /* MS header, MIDI 1.0 */
    6, 0x24, 0x02, 0x01, 0x01, 0,                              /* IN jack, embedded, id 1 (PC -> PSP) */
    6, 0x24, 0x02, 0x02, 0x02, 0,                              /* IN jack, external, id 2 (the buttons) */
    9, 0x24, 0x03, 0x01, 0x03, 1, 0x02, 1, 0,                  /* OUT jack, embedded, id 3, from jack 2 (PSP -> PC) */
    9, 0x24, 0x03, 0x02, 0x04, 1, 0x01, 1, 0,                  /* OUT jack, external, id 4, from jack 1 */
};
static const unsigned char s_cs_ep_in[] = {5, 0x25, 0x01, 1, 0x03}; /* bulk IN fed by embedded OUT jack 3 */
/* after the OUT endpoint: its CS part, then the whole AudioControl interface
 * (number 1, no endpoints) and its header naming streaming interface 0 */
static const unsigned char s_ep_tail[] = {
    5, 0x25, 0x01, 1, 0x01,                /* bulk OUT feeds embedded IN jack 1 */
    9, 0x04, 1, 0, 0, 0x01, 0x01, 0, 0,    /* interface 1: AudioControl */
    9, 0x24, 0x01, 0x00, 0x01, 9, 0, 1, 0, /* AC header 1.0, 1 streaming interface: 0 */
};
#define CONF_TOTAL (9 + 9 + sizeof(s_cs_ms) + 7 + sizeof(s_cs_ep_in) + 7 + sizeof(s_ep_tail))

static struct DeviceDescriptor s_dev = {
    .bLength = 18, .bDescriptorType = 1, .bcdUSB = 0x200, .bDeviceClass = 0, .bDeviceSubClass = 0,
    .bDeviceProtocol = 0, .bMaxPacketSize = 64, .idVendor = 0x054C, .idProduct = UM_PID, .bcdDevice = 0x100,
    .iManufacturer = 0, .iProduct = 3 /* STR_PRODUCT */, .iSerialNumber = 0, .bNumConfigurations = 1,
};
static const struct InterfaceDescriptor s_if_ms = {9, 4, 0, 0, 2, 0x01, 0x03, 0, 0};

/* The SDK's UsbData, with the extra/extralen fields the probes found in its padding. */
struct Layout {
    unsigned char devdesc[20];
    struct {
        void *pconfdesc, *pinterfaces, *pinterdesc, *pendp;
    } config;
    struct {
        unsigned char desc[12];
        void *pinterfaces;
        unsigned char pad1[8];
    } confdesc;
    struct {
        void *pinterdesc[2];
        unsigned intcount;
    } interfaces;
    struct {
        unsigned char desc[12];
        void *pendp;
        const void *extra;
        int extralen;
        unsigned char pad[24];
    } interdesc;
    struct {
        unsigned char desc[8];
        const void *extra;
        int extralen;
    } endp[4];
} __attribute__((packed, aligned(64)));

static struct Layout s_lay[2]; /* hi-speed, full-speed */
static void fill(struct Layout *d, int maxpkt)
{
    memset(d, 0, sizeof(*d));
    memcpy(d->devdesc, &s_dev, sizeof(s_dev));
    d->config.pconfdesc = &d->confdesc;
    d->config.pinterfaces = &d->interfaces;
    d->config.pinterdesc = &d->interdesc;
    d->config.pendp = d->endp;
    const unsigned char conf[9] = {9, 2, CONF_TOTAL & 0xFF, CONF_TOTAL >> 8, 2, 1, 0, 0x80, 250};
    memcpy(d->confdesc.desc, conf, 9);
    d->confdesc.pinterfaces = &d->interfaces;
    d->interfaces.pinterdesc[0] = &d->interdesc;
    d->interfaces.intcount = 1;
    memcpy(d->interdesc.desc, &s_if_ms, 9);
    d->interdesc.pendp = d->endp;
    d->interdesc.extra = s_cs_ms;
    d->interdesc.extralen = sizeof(s_cs_ms);
    const unsigned char in[7] = {7, 5, EP_IN, 2, maxpkt & 0xFF, maxpkt >> 8, 0};
    const unsigned char out[7] = {7, 5, EP_OUT, 2, maxpkt & 0xFF, maxpkt >> 8, 0};
    memcpy(d->endp[0].desc, in, 7); /* endpoint 1 */
    d->endp[0].extra = s_cs_ep_in;
    d->endp[0].extralen = sizeof(s_cs_ep_in);
    memcpy(d->endp[1].desc, out, 7); /* endpoint 2, the last one sent */
    d->endp[1].extra = s_ep_tail;
    d->endp[1].extralen = sizeof(s_ep_tail);
}

/* ------------------------------------------------------------- state */

static struct UsbEndpoint s_ep[3] = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
static struct UsbInterface s_intp = {0xFFFFFFFF, 0, 1};
static struct UsbdDeviceReq s_in_req, s_out_req;
static unsigned char s_rx[512] __attribute__((aligned(64)));
static unsigned char s_tx[64] __attribute__((aligned(64)));

static SceUID s_ev = -1, s_thread = -1;
#define EV_ATTACH 1
#define EV_DETACH 2
#define EV_IN_DONE 4
#define EV_OUT_DONE 8
#define EV_TXQ 32
#define EV_QUIT 64

static UmStatus s_st;

/* 4-byte USB-MIDI packets: to the PC (from the buttons) and from it (for the screen) */
#define Q_N 256
static unsigned s_txq[Q_N], s_rxq[Q_N];
static volatile unsigned s_txq_head, s_txq_tail, s_rxq_head, s_rxq_tail;

/* --------------------------------------------------------- bus callbacks */

static int cb_in_done(struct UsbdDeviceReq *r, int a2, int a3) { sceKernelSetEventFlag(s_ev, EV_IN_DONE); return 0; }
static int cb_out_done(struct UsbdDeviceReq *r, int a2, int a3) { sceKernelSetEventFlag(s_ev, EV_OUT_DONE); return 0; }

/* The product name: NOT WORKING. The bus driver answers GET_DESCRIPTOR(device)
 * from its own copy, in which it sets iManufacturer 1 ("Sony") and iProduct 0
 * for a product ID it doesn't name (it names only Sony's, e.g. 01CB "PSP" Type
 * D); patching that copy in kernel RAM didn't help either (2026-11-26). So the
 * PC never asks for string STR_PRODUCT; it's answered here should it ever. */
#define STR_PRODUCT 3
static const unsigned char s_product[] = {8, 3, 'Q', 0, 'e', 0, 'w', 0};
static struct UsbdDeviceReq s_ctl_req;
static unsigned char s_ctl_reply[64] __attribute__((aligned(64)));

static int cb_ctl_done(struct UsbdDeviceReq *r, int a2, int a3) { return 0; }

static int ep0_send(const void *data, int size, int wlength)
{
    int n = size < wlength ? size : wlength;
    memcpy(s_ctl_reply, data, n);
    dcache_flush(s_ctl_reply, sizeof(s_ctl_reply));
    memset(&s_ctl_req, 0, sizeof(s_ctl_req));
    s_ctl_req.endp = &s_ep[0];
    s_ctl_req.data = s_ctl_reply;
    s_ctl_req.size = n;
    s_ctl_req.func = cb_ctl_done;
    return sceUsbbdReqSend(&s_ctl_req);
}

/* requests the bus driver passes on; logged by the thread */
#define CTL_LOG 8
static volatile unsigned s_ctl_seen[CTL_LOG][2];

static int cb_control(int a1, int a2, struct DeviceRequest *req)
{
    int i = s_st.ctl_count++;
    if (i < CTL_LOG) {
        s_ctl_seen[i][0] = req->bmRequestType | req->bRequest << 8 | req->wValue << 16;
        s_ctl_seen[i][1] = req->wIndex | req->wLength << 16;
    }
    if (req->bmRequestType == 0x80 && req->bRequest == 6 && req->wValue == (0x0300 | STR_PRODUCT)) {
        ep0_send(s_product, sizeof(s_product), req->wLength);
        return 0;
    }
    return (req->bmRequestType & 0x60) ? -1 : 0; /* class/vendor: refused */
}

static int cb_func28(int a1, int a2, int a3) { return 0; }

static int cb_attach(int speed, void *a2, void *a3)
{
    s_st.speed = speed;
    s_st.attaches++;
    sceKernelSetEventFlag(s_ev, EV_ATTACH);
    return 0;
}

static int cb_detach(int a1, int a2, int a3)
{
    s_st.speed = 0;
    sceKernelSetEventFlag(s_ev, EV_DETACH);
    return 0;
}

/* ------------------------------------------------------------- transfers */

static int queue_recv(void)
{
    dcache_flush(s_rx, sizeof(s_rx));
    memset(&s_out_req, 0, sizeof(s_out_req));
    s_out_req.endp = &s_ep[2];
    s_out_req.data = s_rx;
    s_out_req.size = sizeof(s_rx);
    s_out_req.func = cb_out_done;
    return sceUsbbdReqRecv(&s_out_req);
}

static int send_queued(void)
{
    int n = 0;
    while (s_txq_tail != s_txq_head && n < (int)sizeof(s_tx) / 4) {
        unsigned v = s_txq[s_txq_tail % Q_N];
        memcpy(s_tx + n * 4, &v, 4);
        s_txq_tail++;
        n++;
    }
    if (!n)
        return 0;
    dcache_flush(s_tx, sizeof(s_tx));
    memset(&s_in_req, 0, sizeof(s_in_req));
    s_in_req.endp = &s_ep[1];
    s_in_req.data = s_tx;
    s_in_req.size = n * 4;
    s_in_req.func = cb_in_done;
    int r = sceUsbbdReqSend(&s_in_req);
    if (r < 0) {
        s_st.send_err++;
        if (s_st.send_err <= 4) LOG("send: %08x", (unsigned)r);
        return 0;
    }
    return 1;
}

static int midi_thread(SceSize args, void *argp)
{
    int up = 0, sending = 0, logged = 0;
    for (;;) {
        u32 got = 0;
        SceUInt t = 500000;
        sceKernelWaitEventFlag(s_ev, 0x7F, PSP_EVENT_WAITOR | PSP_EVENT_WAITCLEAR, &got, &t);
        if (got & EV_QUIT)
            break;
        while (logged < s_st.ctl_count && logged < CTL_LOG) {
            LOG("ctl %08x %08x", s_ctl_seen[logged][0], s_ctl_seen[logged][1]);
            logged++;
        }
        if (got & EV_DETACH) {
            LOG("detached");
            up = sending = 0;
            continue;
        }
        if ((got & EV_ATTACH) && !up) {
            LOG("attached, speed %d", s_st.speed);
            up = 1;
            sending = 0;
            s_txq_tail = s_txq_head; /* what was pressed while unplugged is old news */
            if (queue_recv() < 0)
                s_st.recv_err++;
        }
        if (!up)
            continue;
        if (got & EV_OUT_DONE) {
            int n = s_out_req.recvsize;
            if (s_out_req.retcode == 0 && n > 0) {
                dcache_flush(s_rx, n); /* drop lines the CPU may have read before the DMA */
                for (int i = 0; i + 4 <= n; i += 4) {
                    unsigned v;
                    memcpy(&v, s_rx + i, 4);
                    if (!(v & 0xFF))
                        continue; /* padding */
                    s_st.recv++;
                    s_st.last_rx = v;
                    if (s_rxq_head - s_rxq_tail < Q_N) {
                        s_rxq[s_rxq_head % Q_N] = v;
                        s_rxq_head++;
                    }
                }
            } else {
                s_st.recv_err++;
            }
            if (queue_recv() < 0)
                s_st.recv_err++;
        }
        if (got & EV_IN_DONE) {
            sending = 0;
            if (s_in_req.retcode == 0) s_st.sent += s_in_req.recvsize / 4;
            else s_st.send_err++;
        }
        if (!sending)
            sending = send_queued();
    }
    return 0;
}

/* --------------------------------------------------------- driver start/stop */

extern struct UsbDriver g_driver;

static int drv_start(int size, void *p)
{
    fill(&s_lay[0], 512);
    fill(&s_lay[1], 64);
    g_driver.devp_hi = s_lay[0].devdesc;
    g_driver.confp_hi = &s_lay[0].config;
    g_driver.devp = s_lay[1].devdesc;
    g_driver.confp = &s_lay[1].config;
    s_st.speed = 0;
    s_txq_head = s_txq_tail = s_rxq_head = s_rxq_tail = 0;
    s_ev = sceKernelCreateEventFlag("QewMidiEv", 0, 0, NULL);
    s_thread = sceKernelCreateThread("QewMidi", midi_thread, 0x18, 0x2000, 0, NULL);
    if (s_ev < 0 || s_thread < 0 || sceKernelStartThread(s_thread, 0, NULL) < 0) {
        LOG("event %08x thread %08x", (unsigned)s_ev, (unsigned)s_thread);
        return -1;
    }
    LOG("driver start, configuration %d bytes", (int)CONF_TOTAL);
    return 0;
}

static int drv_stop(int size, void *p)
{
    if (s_thread >= 0) {
        sceKernelSetEventFlag(s_ev, EV_QUIT);
        SceUInt t = 1000000;
        if (sceKernelWaitThreadEnd(s_thread, &t) < 0)
            sceKernelTerminateThread(s_thread);
        sceKernelDeleteThread(s_thread);
        s_thread = -1;
    }
    if (s_ev >= 0) {
        sceKernelDeleteEventFlag(s_ev);
        s_ev = -1;
    }
    s_st.speed = 0;
    LOG("driver stop");
    return 0;
}

static unsigned char s_str[] = {14, 3, 'P', 0, 'S', 0, 'P', 0, ' ', 0, 'D', 0, 'J', 0};

struct UsbDriver g_driver = {
    UM_DRIVER, 3, s_ep, &s_intp,
    NULL, NULL, NULL, NULL,
    (struct StringDescriptor *)s_str,
    cb_control, cb_func28, cb_attach, cb_detach,
    0, drv_start, drv_stop, NULL,
};

/* --------------------------------------------- called by the EBOOT (kubridge) */

int umStatus(UmStatus *out)
{
    memcpy(out, &s_st, sizeof(s_st));
    return 0;
}

/* one USB-MIDI event packet: byte 0 = cable/CIN, then the 3 MIDI bytes */
int umSend(unsigned packet)
{
    if (!s_st.speed || s_ev < 0)
        return -1;
    if (s_txq_head - s_txq_tail >= Q_N)
        return -2;
    s_txq[s_txq_head % Q_N] = packet;
    s_txq_head++;
    sceKernelSetEventFlag(s_ev, EV_TXQ);
    return 0;
}

/* up to max packets from the PC into out; returns how many */
int umRecv(unsigned *out, int max)
{
    int n = 0;
    while (n < max && s_rxq_tail != s_rxq_head) {
        out[n++] = s_rxq[s_rxq_tail % Q_N];
        s_rxq_tail++;
    }
    return n;
}

/* The buttons as the kernel sees them: HOME (and the other system buttons)
 * only show up here, never in a user program's pad reads. */
unsigned umButtons(void)
{
    SceCtrlData pad;
    if (sceCtrlPeekBufferPositive(&pad, 1) <= 0)
        return 0;
    return pad.Buttons;
}

/* ------------------------------------------------------------ module entry */

int module_start(SceSize args, void *argp)
{
    if (args > 0 && argp) {
        int n = args < sizeof(s_log) - 1 ? (int)args : (int)sizeof(s_log) - 1;
        memcpy(s_log, argp, n);
        s_log[n] = 0;
        SceUID fd = sceIoOpen(s_log, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
        if (fd >= 0) sceIoClose(fd);
    }
    s_st.registered = sceUsbbdRegister(&g_driver);
    LOG("Qew usbmidi: sceUsbbdRegister %08x", (unsigned)s_st.registered);
    return s_st.registered < 0 ? 1 : 0;
}

int module_stop(SceSize args, void *argp)
{
    int r = sceUsbbdUnregister(&g_driver);
    LOG("sceUsbbdUnregister %08x", (unsigned)r);
    return 0;
}
