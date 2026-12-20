/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * minimal xHCI + USB HID boot-protocol keyboard driver.
 *
 * The firmware (EDK2 XhciDxe) halts the controller on ExitBootServices, so the
 * kernel re-initialises xhci from scratch:
 *   PCI ECAM scan -> xHCI reset -> command/event rings -> enable slot ->
 *   address device -> enumerate HID boot keyboard -> configure EP1 ->
 *   poll interrupt IN reports.
 *
 * Only the first HID boot keyboard found is used.  No interrupts are used;
 * everything is polled.  Input is delivered through a small ASCII queue,
 * which the shell polls alongside UART0.
 */
#include "usbkbd.h"

/* ---------------- PCI / xHCI register offsets ---------------------------- */
#define PCIE_ECAM_BASE	0x30000000UL
#define PCI_CMD_OFF	0x04
#define PCI_BAR0_OFF	0x10

#define XHC_CAPLENGTH	0x00
#define XHC_HCSPARAMS1	0x04
#define XHC_HCCPARAMS	0x10
#define XHC_DBOFF	0x14
#define XHC_RTSOFF	0x18

#define XHC_OP_USBCMD	0x00
#define XHC_OP_USBSTS	0x04
#define XHC_OP_CRCR	0x18
#define XHC_OP_DCBAAP	0x30
#define XHC_OP_CONFIG	0x38
#define XHC_OP_PORTSC	0x400

#define USBCMD_RUN	(1U << 0)
#define USBCMD_HCRST	(1U << 1)
#define USBSTS_HCHALTED	(1U << 0)
#define USBSTS_CNR	(1U << 11)
#define USBSTS_HCE	(1U << 12)

#define PORTSC_CCS	(1U << 0)
#define PORTSC_PED	(1U << 1)
#define PORTSC_RESET	(1U << 4)
#define PORTSC_PP	(1U << 9)
#define PORTSC_PS_SHIFT	10
#define PORTSC_PS_MASK	0xfU

#define XHC_RT_IMAN	0x20
#define XHC_RT_IMOD	0x24
#define XHC_RT_ERSTSZ	0x28
#define XHC_RT_ERSTBA	0x30
#define XHC_RT_ERDP	0x38

/* TRB types */
#define TRB_NORMAL	1
#define TRB_SETUP	2
#define TRB_DATA	3
#define TRB_STATUS	4
#define TRB_LINK	6
#define TRB_ENABLE_SLOT	9
#define TRB_ADDR_DEV	11
#define TRB_CONFIG_EP	12
#define TRB_TRANS_EVENT	32
#define TRB_CMD_EVENT	33

#define TRB_CYCLE	(1U << 0)
#define TRB_TC		(1U << 1)
#define TRB_IOC		(1U << 5)
#define TRB_IDT		(1U << 6)
#define TRB_ISP		(1U << 2)
#define TRB_TYPE(t)	((uint32_t)(t) << 10)

#define CC_SUCCESS	1
#define CC_SHORT_PKT	13

#define XHCI_PORT_COUNT	16
#define RING_TRBS	16

typedef struct {
	volatile uint32_t w[4];
} trb_t;

/* ---------------- static, 64-byte aligned DMA buffers ------------------- */

static trb_t cmd_ring[RING_TRBS]	__attribute__((aligned(64)));
static trb_t event_ring[RING_TRBS]	__attribute__((aligned(64)));
static uint32_t erst[4]			__attribute__((aligned(64)));
static uint64_t dcbaa[32]		__attribute__((aligned(64)));
static uint8_t input_ctx[4096]		__attribute__((aligned(64)));
static uint8_t output_ctx[2048]		__attribute__((aligned(64)));
static trb_t ep0_ring[RING_TRBS]	__attribute__((aligned(64)));
static trb_t ep1_ring[RING_TRBS]	__attribute__((aligned(64)));
static uint8_t xfer_buf[512]		__attribute__((aligned(64)));

static volatile uint8_t *mmio;
static volatile uint8_t *op, *rt, *db;
static uint32_t ctx_size = 64;
static uint32_t max_ports;
static uint32_t slot_id;
static uint32_t port_speed;
static uint32_t ep1_max_packet = 8;
static uint32_t ep1_interval = 10;

static uint32_t cmd_enqueue, cmd_cycle = 1;
static uint32_t ev_dequeue, ev_cycle = 1;
static uint32_t ep0_enqueue, ep0_cycle = 1;
static uint32_t ep1_enqueue, ep1_cycle = 1;

/* keyboard input queue */
#define KB_BUFSZ 128
static char kb_buf[KB_BUFSZ];
static uint32_t kb_head, kb_tail;
static uint8_t prev_keys[6];
static int have_prev;

/* ---------------- debug output (direct UART) ----------------------------- */

#define USB_DBG 0
#if USB_DBG
#define UART_BASE 0x10000000UL
static void dbg(const char *s)
{
	while (*s) {
		while (!(*(volatile uint8_t *)(UART_BASE + 5) & 0x20))
			;
		*(volatile uint8_t *)UART_BASE = (uint8_t)*s++;
	}
}
static void dbg_hex(uint32_t v)
{
	char b[9];
	for (int i = 7; i >= 0; i--) {
		int d = (int)(v & 0xf);
		b[i] = (d < 10) ? (char)('0' + d) : (char)('A' + d - 10);
		v >>= 4;
	}
	b[8] = 0;
	dbg(b);
}
#else
#define dbg(s) ((void)0)
#define dbg_hex(v) ((void)0)
#endif

/* ---------------- low-level MMIO ---------------------------------------- */

static uint32_t rd32(volatile uint8_t *p)
{
	return *(volatile uint32_t *)p;
}

static void wr32(volatile uint8_t *p, uint32_t v)
{
	*(volatile uint32_t *)p = v;
}

static void delay_us(uint32_t us)
{
	/* ~1 us per iteration at QEMU's TCG speed; good enough for timeouts. */
	while (us--)
		__asm__ volatile ("nop");
}

/* ---------------- ring helpers ------------------------------------------ */

static void ring_init(trb_t *ring, uint32_t *enqueue, uint32_t *cycle)
{
	for (uint32_t i = 0; i < RING_TRBS; i++) {
		ring[i].w[0] = 0;
		ring[i].w[1] = 0;
		ring[i].w[2] = 0;
		ring[i].w[3] = 0;
	}
	/* Link TRB at the end pointing back to the start. */
	uint64_t base = (uint64_t)(uintptr_t)ring;
	trb_t *link = &ring[RING_TRBS - 1];
	link->w[0] = (uint32_t)base;
	link->w[1] = (uint32_t)(base >> 32);
	link->w[2] = 0;
	/* EDK2 convention: PCS=1, RCS=1, link cycle=0 so an untouched ring
	 * looks empty to the controller.  TC toggles the cycle on wrap. */
	link->w[3] = TRB_TC | TRB_TYPE(TRB_LINK);
	*enqueue = 0;
	*cycle = 1;
}

/* Advance enqueue pointer; on wrap update the link TRB cycle and toggle PCS. */
static void ring_advance(trb_t *ring, uint32_t *enqueue, uint32_t *cycle)
{
	(*enqueue)++;
	if (*enqueue >= RING_TRBS - 1) {
		*enqueue = 0;
		trb_t *link = &ring[RING_TRBS - 1];
		link->w[3] = (*cycle & 1) | TRB_TC | TRB_TYPE(TRB_LINK);
		*cycle ^= 1;
	}
}

static int ev_next(uint32_t *ev)
{
	trb_t *e = &event_ring[ev_dequeue];
	uint32_t type;

	if ((e->w[3] & 1) != ev_cycle)
		return 0;

	ev[0] = e->w[0];
	ev[1] = e->w[1];
	ev[2] = e->w[2];
	ev[3] = e->w[3];
	type = (ev[3] >> 10) & 0x3f;

	ev_dequeue++;
	if (ev_dequeue >= RING_TRBS) {
		ev_dequeue = 0;
		ev_cycle ^= 1;
	}
	uint64_t next = (uint64_t)(uintptr_t)&event_ring[ev_dequeue];
	wr32(rt + XHC_RT_ERDP, (uint32_t)next | 8);
	wr32(rt + XHC_RT_ERDP + 4, (uint32_t)(next >> 32));

	return (int)type;
}

static int wait_cmd(uint64_t trb_phys, uint32_t *slot_out)
{
	uint32_t ev[4];
	int printed = 0;
	for (uint32_t i = 0; i < 2000000; i++) {
		int type = ev_next(ev);
		if (type && !printed) {
			dbg("[xhci] event type="); dbg_hex((uint32_t)type);
			dbg(" cc="); dbg_hex((ev[2] >> 24) & 0xff);
			dbg(" ptr="); dbg_hex(ev[0]); dbg(" want=");
			dbg_hex((uint32_t)trb_phys); dbg("\r\n");
			printed = 1;
		}
		if (type == TRB_CMD_EVENT) {
			uint64_t ptr = ((uint64_t)ev[1] << 32) | ev[0];
			if (ptr == trb_phys) {
				uint32_t cc = (ev[2] >> 24) & 0xff;
				if (slot_out)
					*slot_out = (ev[3] >> 24) & 0xff;
				return cc == CC_SUCCESS ? 0 : -1;
			}
		}
	}
	return -1;
}

static int wait_transfer(uint64_t trb_phys, uint32_t *len_out)
{
	uint32_t ev[4];
	for (uint32_t i = 0; i < 2000000; i++) {
		int type = ev_next(ev);
		if (type == TRB_TRANS_EVENT) {
			uint64_t ptr = ((uint64_t)ev[1] << 32) | ev[0];
			if (ptr == trb_phys) {
				uint32_t cc = (ev[2] >> 24) & 0xff;
				if (len_out)
					*len_out = ev[2] & 0xffffff;
				return (cc == CC_SUCCESS || cc == CC_SHORT_PKT) ? 0 : -1;
			}
		}
	}
	return -1;
}

/* ---------------- controller init --------------------------------------- */

static uint64_t find_xhci(void)
{
	for (uint32_t dev = 0; dev < 32; dev++) {
		volatile uint8_t *cfg = (volatile uint8_t *)(PCIE_ECAM_BASE + (dev << 15));
		uint32_t vid = rd32(cfg) & 0xffff;
		uint32_t cls, bar, hi;

		if (vid == 0xffff || vid == 0)
			continue;
		cls = rd32(cfg + 8);
		if (((cls >> 24) & 0xff) != 0x0c || ((cls >> 16) & 0xff) != 0x03)
			continue;

		bar = rd32(cfg + PCI_BAR0_OFF);
		if (bar & 1)
			continue;	/* I/O BAR: unsupported */
		hi = rd32(cfg + PCI_BAR0_OFF + 4);
		/* Re-enable memory space + bus master (EDK2 may have disabled them). */
		wr32(cfg + PCI_CMD_OFF, rd32(cfg + PCI_CMD_OFF) | 0x7);
		return ((uint64_t)hi << 32) | (bar & ~0xfU);
	}
	return 0;
}

static int xhci_init(uint64_t base)
{
	uint32_t caplen, hcs1, dboff, rtsoff, sts;
	uint64_t p;

	mmio = (volatile uint8_t *)(uintptr_t)base;
	caplen = mmio[XHC_CAPLENGTH];
	hcs1 = rd32(mmio + XHC_HCSPARAMS1);
	max_ports = (hcs1 >> 24) & 0xff;
	/* QEMU's xHCI always uses a 32-byte context stride, regardless of the CSZ bit in HCCPARAMS. */
	ctx_size = 32;
	dboff = rd32(mmio + XHC_DBOFF) & ~0x1fU;
	rtsoff = rd32(mmio + XHC_RTSOFF) & ~0x1fU;
	op = mmio + caplen;
	rt = mmio + rtsoff;
	db = mmio + dboff;
	dbg("[xhci] cap="); dbg_hex(caplen);
	dbg(" ports="); dbg_hex(max_ports);
	dbg(" ctx="); dbg_hex(ctx_size);
	dbg(" dboff="); dbg_hex(dboff);
	dbg(" rtsoff="); dbg_hex(rtsoff);
	dbg("\r\n");

	/* Firmware halts the controller on ExitBootServices.  Reset it to clear
	 * stale slots/errors, then re-program our own rings. */
	wr32(op + XHC_OP_USBCMD, USBCMD_HCRST);
	for (uint32_t i = 0; i < 1000000; i++)
		if (!(rd32(op + XHC_OP_USBCMD) & USBCMD_HCRST))
			break;
	for (uint32_t i = 0; i < 1000000; i++) {
		uint32_t s = rd32(op + XHC_OP_USBSTS);
		if ((s & USBSTS_HCHALTED) && !(s & USBSTS_CNR))
			break;
	}

	dbg("[xhci] after reset sts="); dbg_hex(rd32(op + XHC_OP_USBSTS));
	dbg(" cmd="); dbg_hex(rd32(op + XHC_OP_USBCMD)); dbg("\r\n");

	/* Device context base array. */
	for (uint32_t i = 0; i < 32; i++)
		dcbaa[i] = 0;
	__asm__ volatile ("fence rw, rw" ::: "memory");
	wr32(op + XHC_OP_DCBAAP, (uint32_t)(uintptr_t)dcbaa);
	wr32(op + XHC_OP_DCBAAP + 4, (uint32_t)((uintptr_t)dcbaa >> 32));
	wr32(op + XHC_OP_CONFIG, hcs1 & 0xff);   /* MaxSlotsEn */

	/* Command ring. */
	ring_init(cmd_ring, &cmd_enqueue, &cmd_cycle);
	p = (uint64_t)(uintptr_t)cmd_ring | 1;  /* RCS */
	wr32(op + XHC_OP_CRCR, (uint32_t)p | 1);   /* RCS, clear CS/CA */
	wr32(op + XHC_OP_CRCR + 4, (uint32_t)(p >> 32));

	/* Event ring: one segment, 16 TRBs, no interrupts (polled). */
	for (uint32_t i = 0; i < RING_TRBS; i++) {
		event_ring[i].w[0] = 0;
		event_ring[i].w[1] = 0;
		event_ring[i].w[2] = 0;
		event_ring[i].w[3] = 0;
	}
	ev_dequeue = 0;
	ev_cycle = 1;
	p = (uint64_t)(uintptr_t)event_ring;
	erst[0] = (uint32_t)p;
	erst[1] = (uint32_t)(p >> 32);
	erst[2] = RING_TRBS;
	erst[3] = 0;
	/* Make the ERST contents visible before telling the controller where it
	 * is (QEMU reads it on the ERSTBA high write). */
	__asm__ volatile ("fence rw, rw" ::: "memory");
	wr32(rt + XHC_RT_ERSTSZ, 1);
	wr32(rt + XHC_RT_ERDP, (uint32_t)p);
	wr32(rt + XHC_RT_ERDP + 4, (uint32_t)(p >> 32));
	wr32(rt + XHC_RT_ERSTBA, (uint32_t)(uintptr_t)erst);
	wr32(rt + XHC_RT_ERSTBA + 4, (uint32_t)((uintptr_t)erst >> 32));
	wr32(rt + XHC_RT_IMAN, rd32(rt + XHC_RT_IMAN) | 1);  /* IE */

	dbg("[xhci] before start sts="); dbg_hex(rd32(op + XHC_OP_USBSTS));
	dbg(" crcr="); dbg_hex(rd32(op + XHC_OP_CRCR)); dbg("\r\n");
	dbg("[xhci] erstsz="); dbg_hex(rd32(rt + XHC_RT_ERSTSZ));
	dbg(" erstba="); dbg_hex(rd32(rt + XHC_RT_ERSTBA));
	dbg(" erdp="); dbg_hex(rd32(rt + XHC_RT_ERDP));
	dbg(" seg0="); dbg_hex(erst[0]); dbg(" segsz="); dbg_hex(erst[2]); dbg("\r\n");

	/* Start. */
	sts = rd32(op + XHC_OP_USBCMD);
	wr32(op + XHC_OP_USBCMD, (sts & ~(uint32_t)USBCMD_HCRST) | USBCMD_RUN);
	for (uint32_t i = 0; i < 1000000; i++) {
		uint32_t s = rd32(op + XHC_OP_USBSTS);
		if (!(s & USBSTS_HCHALTED) && !(s & USBSTS_CNR))
			break;
	}
	delay_us(2000);
	sts = rd32(op + XHC_OP_USBSTS);
	dbg("[xhci] started sts="); dbg_hex(sts); dbg("\r\n");
	if ((sts & USBSTS_HCHALTED) || (sts & USBSTS_HCE))
		return -1;

	/* Reset the first connected port and remember its speed. */
	if (max_ports > XHCI_PORT_COUNT)
		max_ports = XHCI_PORT_COUNT;
	for (uint32_t port = 1; port <= max_ports; port++) {
		volatile uint8_t *sc = op + XHC_OP_PORTSC + (port - 1) * 0x10;
		uint32_t s = rd32(sc);

		if (!(s & PORTSC_CCS))
			continue;
		if (!(s & PORTSC_CCS))
			continue;
		wr32(sc, (s | PORTSC_PP) & ~(uint32_t)PORTSC_RESET);
		delay_us(20000);
		s = rd32(sc);
		wr32(sc, (s & ~0x00f00000U) | PORTSC_RESET);
		for (uint32_t i = 0; i < 1000000; i++) {
			s = rd32(sc);
			if (s & PORTSC_PED)
				break;
			delay_us(100);
		}
		if (!(s & PORTSC_PED))
			continue;
		port_speed = (s >> PORTSC_PS_SHIFT) & PORTSC_PS_MASK;
		return (int)port;
	}
	return -1;
}

/* ---------------- input context helpers --------------------------------- */

static uint8_t *ic_slot(void) { return input_ctx + ctx_size; }
static uint8_t *ic_ep(uint32_t dci) { return input_ctx + ctx_size * (1 + dci); }

static void ic_set_add(uint32_t mask)
{
	uint32_t *icc = (uint32_t *)input_ctx;
	for (uint32_t i = 0; i < ctx_size / 4; i++)
		icc[i] = 0;
	icc[1] = mask;
}

static void set_ep_ctx(uint8_t *ctx, uint32_t type, uint32_t cerr,
		uint32_t max_packet, uint32_t interval, uint64_t ring_phys)
{
	uint32_t *d = (uint32_t *)ctx;
	for (uint32_t i = 0; i < ctx_size / 4; i++)
		d[i] = 0;
	d[0] = (interval & 0xff) << 16;
	/* Endpoint Context DW1: CErr[2:1], EPType[5:3], HID bit7,
	 * MaxPacketSize[31:16] (as in EDK2 ENDPOINT_CONTEXT). */
	d[1] = ((cerr & 3) << 1) | ((type & 7) << 3) |
		   ((max_packet & 0xffff) << 16);
	d[2] = (uint32_t)((ring_phys & ~0xfULL) | 1U);  /* DCS = 1 */
	d[3] = (uint32_t)(ring_phys >> 32);
}

static int xhci_command(uint32_t type, uint32_t slot, uint64_t param, uint32_t *slot_out)
{
	trb_t *t = &cmd_ring[cmd_enqueue];
	uint64_t phys = (uint64_t)(uintptr_t)t;
	uint32_t control = 0;

	t->w[0] = (uint32_t)param;
	t->w[1] = (uint32_t)(param >> 32);
	t->w[2] = 0;
	if (type == TRB_ADDR_DEV || type == TRB_CONFIG_EP || type == TRB_ENABLE_SLOT)
		control = (uint32_t)(slot << 24);
	t->w[3] = control | cmd_cycle | TRB_TYPE(type);
	__asm__ volatile ("fence rw, rw" ::: "memory");

	wr32(db, 0);		/* command-ring doorbell */
	delay_us(1000);
	dbg("[cmd] trb="); dbg_hex((uint32_t)t); dbg(" cyc="); dbg_hex(t->w[3]);
	dbg(" ev0="); dbg_hex(event_ring[0].w[3]);
	dbg(" sts="); dbg_hex(rd32(op + XHC_OP_USBSTS));
	dbg(" erdp="); dbg_hex(rd32(rt + XHC_RT_ERDP)); dbg("\r\n");
	int rc = wait_cmd(phys, slot_out);

	ring_advance(cmd_ring, &cmd_enqueue, &cmd_cycle);
	return rc;
}

/* ---------------- control transfers ------------------------------------- */

static int control_transfer(uint8_t bmRequestType, uint8_t bRequest,
		uint16_t wValue, uint16_t wIndex, uint16_t wLength, int data_in)
{
	uint32_t last_phys;
	uint32_t trt = (wLength == 0) ? 0 : (data_in ? 3 : 2); /* Setup TRB TRT */
	uint32_t cc;

	/* Keep enqueueing on the same ring; re-initialising it would make the
	 * controller's dequeue pointer see stale cycle bits. */

	/* SETUP stage */
	trb_t *s = &ep0_ring[ep0_enqueue++];
	s->w[0] = (uint32_t)bmRequestType | ((uint32_t)bRequest << 8) |
			  ((uint32_t)wValue << 16);
	s->w[1] = (uint32_t)wIndex | ((uint32_t)wLength << 16);
	s->w[2] = 8;		/* setup packet size */
	s->w[3] = ep0_cycle | TRB_IDT | TRB_TYPE(TRB_SETUP) | (trt << 16);

	/* DATA stage (optional) */
	if (wLength) {
		trb_t *d = &ep0_ring[ep0_enqueue++];
		d->w[0] = (uint32_t)(uintptr_t)xfer_buf;
		d->w[1] = (uint32_t)((uintptr_t)xfer_buf >> 32);
		d->w[2] = wLength;
		d->w[3] = ep0_cycle | TRB_TYPE(TRB_DATA) | (data_in ? (1U << 16) : 0);
	}

	/* STATUS stage (IOC here) */
	trb_t *z = &ep0_ring[ep0_enqueue++];
	z->w[0] = 0;
	z->w[1] = 0;
	z->w[2] = 0;
	z->w[3] = ep0_cycle | TRB_IOC | TRB_TYPE(TRB_STATUS) | (data_in ? 0 : (1U << 16));
	last_phys = (uint32_t)(uintptr_t)z;
	__asm__ volatile ("fence rw, rw" ::: "memory");

	wr32(db + slot_id * 4, 1);	/* DCI 1 = EP0 */
	if (wait_transfer(last_phys, &cc))
		return -1;
	return (int)cc;
}

/* ---------------- HID key decoding -------------------------------------- */

static void kb_putc(char c)
{
	uint32_t next = (kb_tail + 1) % KB_BUFSZ;
	if (next == kb_head)
		return;		/* queue full */
	kb_buf[kb_tail] = c;
	kb_tail = next;
}

static char hid_to_ascii(uint8_t key, int shift)
{
	static const char lower[] = {0,0,0,0,'a','b','c','d','e','f','g','h','i',
		'j','k','l','m', 'n','o','p','q','r','s','t','u','v','w','x','y',
		'z','1','2','3','4','5','6','7','8','9','0'};
	static const char upper[] = {0,0,0,0,'A','B','C','D','E','F','G','H','I',
		'J','K','L','M','N','O','P','Q','R','S','T','U','V','W','X','Y',
		'Z','!','@','#','$','%','^','&','*','(',')'};

	/* tables include four unused entries for keycodes 0x00..0x03 */
	if (key >= 0x04 && key <= 0x27)
		return shift ? upper[key] : lower[key];

	switch (key) {
	case 0x28: return '\r';
	case 0x2a: return '\b';
	case 0x2b: return '\t';
	case 0x2c: return ' ';
	case 0x2d: return shift ? '_' : '-';
	case 0x2e: return shift ? '+' : '=';
	case 0x2f: return shift ? '{' : '[';
	case 0x30: return shift ? '}' : ']';
	case 0x31: return shift ? '|' : '\\';
	case 0x33: return shift ? ':' : ';';
	case 0x34: return shift ? '"' : '\'';
	case 0x35: return shift ? '~' : '`';
	case 0x36: return shift ? '<' : ',';
	case 0x37: return shift ? '>' : '.';
	case 0x38: return shift ? '?' : '/';
	default:   return 0;
	}
}

static int dbg_report;
static void decode_report(const uint8_t *r)
{
	if (!dbg_report) {
		dbg_report = 1;
		dbg("[kbd] first report:");
		for (int i = 0; i < 8; i++) { dbg(" "); dbg_hex(r[i] & 0xff); }
		dbg("\r\n");
	}
	int shift = (r[0] & 0x22) != 0;		/* left/right shift */
	uint8_t keys[6];

	for (int i = 0; i < 6; i++)
		keys[i] = r[2 + i];

	for (int i = 0; i < 6; i++) {
		uint8_t k = keys[i];
		if (!k || k < 0x04)
			continue;
		int repeating = 0;
		if (have_prev)
			for (int j = 0; j < 6; j++)
				if (prev_keys[j] == k) {
					repeating = 1;
					break;
				}
		if (!repeating) {
			char c = hid_to_ascii(k, shift);
			if (c)
				kb_putc(c);
		}
	}

	for (int i = 0; i < 6; i++)
		prev_keys[i] = keys[i];
	have_prev = 1;
}

/* ---------------- public API -------------------------------------------- */
int usbkbd_init(void)
{
	uint64_t base = find_xhci();
	int port;

	dbg("[usb] base="); dbg_hex((uint32_t)base); dbg("\r\n");
	if (!base)
		return -1;
	port = xhci_init(base);
	dbg("[usb] port="); dbg_hex((uint32_t)port);
	dbg(" speed="); dbg_hex(port_speed); dbg("\r\n");
	if (port < 0)
		return -1;

	/* Enable a device slot. */
	if (xhci_command(TRB_ENABLE_SLOT, 0, 0, &slot_id)) {
		dbg("[usb] enable slot failed\r\n");
		return -1;
	}
	dbg("[usb] slot="); dbg_hex(slot_id); dbg("\r\n");
	if (!slot_id || slot_id >= 32)
		return -1;
	dcbaa[slot_id] = (uint64_t)(uintptr_t)output_ctx;
	__asm__ volatile ("fence rw, rw" ::: "memory");

	/* Build input context for Address Device: slot + EP0. */
	for (uint32_t i = 0; i < sizeof(input_ctx); i++)
		input_ctx[i] = 0;
	ic_set_add(0x3);
	{
		uint32_t *sc = (uint32_t *)ic_slot();
		sc[0] = (port_speed << 20) | (1U << 27);/* speed, 1 context entry */
		sc[1] = (uint32_t)port << 16;		/* root hub port */
	}
	ring_init(ep0_ring, &ep0_enqueue, &ep0_cycle);
	set_ep_ctx(ic_ep(1), 4, 3, 64, 0, (uint64_t)(uintptr_t)ep0_ring);
	if (xhci_command(TRB_ADDR_DEV, slot_id, (uint64_t)(uintptr_t)input_ctx, 0)) {
		dbg("[usb] address device failed\r\n");
		return -1;
	}
	dbg("[usb] addressed\r\n");

	/* GET_DESCRIPTOR(Device) */
	if (control_transfer(0x80, 6, 0x0100, 0, 18, 1) < 0) {
		dbg("[usb] get device desc failed\r\n");
		return -1;
	}
	dbg("[usb] dev desc ok\r\n");

	/* GET_DESCRIPTOR(Configuration, 9 bytes) */
	if (control_transfer(0x80, 6, 0x0200, 0, 9, 1) < 0) {
		dbg("[usb] get config desc failed\r\n");
		return -1;
	}
	uint16_t total = (uint16_t)(xfer_buf[2] | (xfer_buf[3] << 8));
	uint8_t config_value = xfer_buf[5];
	dbg("[usb] cfg total="); dbg_hex(total); dbg("\r\n");
	for (uint32_t i = 0; i < 40; i++) {
		if ((i & 7) == 0)
			dbg("\r\n[cfg] ");
		dbg_hex(xfer_buf[i] & 0xff); dbg(" ");
	}
	dbg("\r\n");
	if (total < 9 || total > sizeof(xfer_buf))
		total = 9;

	/* Full configuration descriptor. */
	if (control_transfer(0x80, 6, 0x0200, 0, total, 1) < 0) {
		dbg("[usb] get full config failed\r\n");
		return -1;
	}

	/* Scan the whole configuration descriptor for a HID boot interface and
	 * its interrupt IN endpoint.  Some firmwares insert extra descriptors. */
	uint32_t interface = 0, found = 0;
	for (uint32_t off = 0; off + 2 <= total; ) {
		uint8_t len = xfer_buf[off];
		uint8_t type = xfer_buf[off + 1];
		if (len < 2 || off + len > total)
			break;
		if (type == 4 && len >= 9) {		/* interface */
			interface = xfer_buf[off + 2];
			if (xfer_buf[off + 5] == 3 &&	/* HID class */
				xfer_buf[off + 6] == 1)	/* boot interface */
				found = 1;
		} else if (type == 5 && len >= 7 && found) { /* endpoint */
			uint8_t addr = xfer_buf[off + 2];
			uint8_t attrs = xfer_buf[off + 3];
			if ((addr & 0x80) && (attrs & 3) == 3) { /* interrupt IN */
				ep1_max_packet = (uint32_t)(xfer_buf[off + 4] | (xfer_buf[off + 5] << 8)) & 0x7ff;
				ep1_interval = xfer_buf[off + 6];
				if (!ep1_max_packet)
					ep1_max_packet = 8;
				found = 2;
				break;
			}
		}
		off += len;
	}
	dbg("[usb] hid found="); dbg_hex(found); dbg("\r\n");
	if (found != 2)
		return -1;

	/* SET_CONFIGURATION */
	if (control_transfer(0x00, 9, config_value, 0, 0, 0) < 0) {
		dbg("[usb] set config failed\r\n");
		return -1;
	}
	/* HID SET_PROTOCOL(boot) */
	if (control_transfer(0x21, 0x0b, 0, interface, 0, 0) < 0) {
		dbg("[usb] set protocol failed\r\n");
		return -1;
	}
	dbg("[usb] configured\r\n");

	/* Configure EP1 (DCI 2) as interrupt IN. */
	for (uint32_t i = 0; i < sizeof(input_ctx); i++)
		input_ctx[i] = 0;
	/* EP1 IN has DCI = 2*1 + 1 = 3.  QEMU requires A0 set, A1 clear. */
	ic_set_add(0x1 | (1U << 3));
	{
		uint32_t *sc = (uint32_t *)ic_slot();
		sc[0] = 3U << 27;	/* Context Entries = 3 */
	}
	set_ep_ctx(ic_ep(3), 7, 3, ep1_max_packet, ep1_interval, (uint64_t)(uintptr_t)ep1_ring);
	ring_init(ep1_ring, &ep1_enqueue, &ep1_cycle);
	if (xhci_command(TRB_CONFIG_EP, slot_id, (uint64_t)(uintptr_t)input_ctx, 0)) {
		dbg("[usb] config ep failed\r\n");
		return -1;
	}
	dbg("[usb] ep1 armed\r\n");

	/* Post the first interrupt IN request. */
	trb_t *t = &ep1_ring[ep1_enqueue++];
	t->w[0] = (uint32_t)(uintptr_t)xfer_buf;
	t->w[1] = (uint32_t)((uintptr_t)xfer_buf >> 32);
	t->w[2] = ep1_max_packet;
	t->w[3] = ep1_cycle | TRB_IOC | TRB_TYPE(TRB_NORMAL);
	__asm__ volatile ("fence rw, rw" ::: "memory");
	wr32(db + slot_id * 4, 3);	/* DCI 3 = EP1 IN */

	kb_head = kb_tail = 0;
	have_prev = 0;
	return 0;
}

void usbkbd_poll(void)
{
	uint32_t ev[4];
	uint32_t len;

	if (!mmio)
		return;
	for (int i = 0; i < 4; i++) {
		int type = ev_next(ev);
		if (type != TRB_TRANS_EVENT)
			continue;
		uint32_t cc = (ev[2] >> 24) & 0xff;
		if (cc != CC_SUCCESS && cc != CC_SHORT_PKT)
			continue;
		decode_report(xfer_buf);
		len = ev[2] & 0xffffff;
		(void)len;

		/* Re-arm endpoint 1 with the opposite cycle bit. */
		trb_t *t = &ep1_ring[ep1_enqueue];
		t->w[0] = (uint32_t)(uintptr_t)xfer_buf;
		t->w[1] = (uint32_t)((uintptr_t)xfer_buf >> 32);
		t->w[2] = ep1_max_packet;
		t->w[3] = ep1_cycle | TRB_IOC | TRB_TYPE(TRB_NORMAL);
		__asm__ volatile ("fence rw, rw" ::: "memory");
		ring_advance(ep1_ring, &ep1_enqueue, &ep1_cycle);
		wr32(db + slot_id * 4, 3);
	}
}

char usbkbd_getc(void)
{
	usbkbd_poll();
	if (kb_head == kb_tail)
		return 0;
	char c = kb_buf[kb_head];
	kb_head = (kb_head + 1) % KB_BUFSZ;
	return c;
}
