#include <gccore.h>
#include <ogc/usb.h>
#include "xbox360.h"
#include "usbinput.h"

// Xbox 360 wired report format, from up to XBOX360_MAX_PADS pads at once.
// Each pad gets the first free slot when it attaches, and the slot is its player:
// slot 0 is player 1, slot 1 is player 2. The LED shows the player.

#define USB_CLASS_XBOX360 0xFF
#define XBOX360_VID 0x045e
#define XBOX360_PID 0x028e
#define XBOX360_TRIGGER_THRESHOLD 128
#define XBOX360_MAX_PADS 4

// XInput pads that speak the Xbox 360 wired report format under their own ids
#define EIGHTBITDO_VID 0x2dc8
#define EIGHTBITDO_ULTIMATE2C_PID 0x310a  // Ultimate 2C Wireless on its 2.4G dongle

typedef struct
{
	s32 fd;            // 0 = slot free
	s32 deviceId;      // the USB list entry this pad came from
	u8 endpointIn;
	u8 endpointOut;

	// Written from the USB read callback, latched once per frame by XBOX360_ScanPads()
	volatile u32 reportButtons;
	volatile s16 reportSticks[4];  // raw [-32768, 32767]: lx, ly, rx, ry

	UsbInputButtons buttons;
	s16 sticks[4];  // -128..127: lx, ly, rx, ry
} Pad;

static Pad pads[XBOX360_MAX_PADS];
static u8 bConfigurationValue = 1;

static bool isKnownXInputId(u16 vid, u16 pid)
{
	return (vid == XBOX360_VID && pid == XBOX360_PID) ||
		(vid == EIGHTBITDO_VID && pid == EIGHTBITDO_ULTIMATE2C_PID);
}

static bool isXBOX360(usb_device_entry dev)
{
	return isKnownXInputId(dev.vid, dev.pid);
}

// Picks the IN endpoint: 0x81 on a Microsoft pad, the first IN endpoint on others
static bool isXBOX360Gamepad(usb_devdesc devdesc, u8 *endpointIn)
{
	if (!isKnownXInputId(devdesc.idVendor, devdesc.idProduct))
	{
		return false;
	}
	u8 first = UsbInput_FirstEndpoint(&devdesc);
	if (devdesc.idVendor == XBOX360_VID)
	{
		*endpointIn = 0x81;
		return first == 0x81;
	}
	if (first == USBINPUT_NO_ENDPOINT || (first & 0x80) == 0)
	{
		return false;
	}
	*endpointIn = first;
	return true;
}

// Button layout
// A=3,10  B=3,20  X=3,40  Y=3,80
// Up=2,01 Down=2,02 Left=2,04 Right=2,08
// LB=3,01 RB=3,02 LT=4,FF RT=5,FF (analog triggers)
// L3=2,40 R3=2,80 Guide=3,04 Start=2,10 Back=2,20
// LStickX=6/7 LStickY=8/9 RStickX=10/11 RStickY=12/13 (<low byte>,<high byte>)
static void parseReport(Pad *p, const u8 *report, s32 length)
{
	// NOTE: The four startup messages have res = 3 and can be ignored
	if (length != 20)
	{
		return;
	}

	u32 b = 0;
	b |= (report[2] & 0x01) ? XBOX360_BUTTON_UP    : 0;
	b |= (report[2] & 0x02) ? XBOX360_BUTTON_DOWN  : 0;
	b |= (report[2] & 0x04) ? XBOX360_BUTTON_LEFT  : 0;
	b |= (report[2] & 0x08) ? XBOX360_BUTTON_RIGHT : 0;
	b |= (report[2] & 0x10) ? XBOX360_BUTTON_START : 0;
	b |= (report[2] & 0x20) ? XBOX360_BUTTON_BACK  : 0;
	b |= (report[2] & 0x40) ? XBOX360_BUTTON_L3    : 0;
	b |= (report[2] & 0x80) ? XBOX360_BUTTON_R3    : 0;

	b |= (report[3] & 0x01) ? XBOX360_BUTTON_LB : 0;
	b |= (report[3] & 0x02) ? XBOX360_BUTTON_RB : 0;
	b |= (report[3] & 0x10) ? XBOX360_BUTTON_A  : 0;
	b |= (report[3] & 0x20) ? XBOX360_BUTTON_B  : 0;
	b |= (report[3] & 0x40) ? XBOX360_BUTTON_X  : 0;
	b |= (report[3] & 0x80) ? XBOX360_BUTTON_Y  : 0;
	b |= (report[3] & 0x04) ? XBOX360_BUTTON_GUIDE : 0;

	// analog triggers, reported as buttons past a threshold
	b |= (report[4] > XBOX360_TRIGGER_THRESHOLD) ? XBOX360_BUTTON_LT : 0;
	b |= (report[5] > XBOX360_TRIGGER_THRESHOLD) ? XBOX360_BUTTON_RT : 0;

	p->reportButtons = b;

	// sticks stay analog: the caller turns them into directions where it wants that
	p->reportSticks[0] = (int16_t)((report[7]  << 8) | report[6]);
	p->reportSticks[1] = (int16_t)((report[9]  << 8) | report[8]);
	p->reportSticks[2] = (int16_t)((report[11] << 8) | report[10]);
	p->reportSticks[3] = (int16_t)((report[13] << 8) | report[12]);
}

// The reader's callback carries no context, so each slot has its own
static void onReport0(const u8 *r, s32 n) { parseReport(&pads[0], r, n); }
static void onReport1(const u8 *r, s32 n) { parseReport(&pads[1], r, n); }
static void onReport2(const u8 *r, s32 n) { parseReport(&pads[2], r, n); }
static void onReport3(const u8 *r, s32 n) { parseReport(&pads[3], r, n); }

static u8 ATTRIBUTE_ALIGN(32) bufs[XBOX360_MAX_PADS][32];
static UsbReader readers[XBOX360_MAX_PADS] = {
	{ .buf = bufs[0], .size = sizeof(bufs[0]), .onReport = &onReport0 },
	{ .buf = bufs[1], .size = sizeof(bufs[1]), .onReport = &onReport1 },
	{ .buf = bufs[2], .size = sizeof(bufs[2]), .onReport = &onReport2 },
	{ .buf = bufs[3], .size = sizeof(bufs[3]), .onReport = &onReport3 },
};

static void turnOnLED(int slot)
{
	uint8_t ATTRIBUTE_ALIGN(32) buf[] = { 0x01, 0x03, (uint8_t)(0x06 + slot) };
	USB_WriteIntrMsg(pads[slot].fd, pads[slot].endpointOut, sizeof(buf), buf);
}

static void clearPad(Pad *p)
{
	p->fd = 0;
	p->deviceId = 0;
	p->reportButtons = 0;
	for (int i = 0; i < 4; i++)
	{
		p->reportSticks[i] = 0;
		p->sticks[i] = 0;
	}
	UsbInputButtons_Clear(&p->buttons);
}

static int removal_cb(int, void *usrdata)
{
	s32 fd = (s32) usrdata;
	for (int i = 0; i < XBOX360_MAX_PADS; i++)
	{
		if (pads[i].fd != 0 && pads[i].fd == fd)
		{
			UsbReader_Stop(&readers[i]);
			clearPad(&pads[i]);
			UsbInput_DeferClose(fd);
			UsbInput_Rescan();
			break;
		}
	}
	return 1;
}

// The first interrupt OUT endpoint, for the LED.
// Adapted from RetroArch input/drivers_hid/wiiusb_hid.c#wiiusb_get_description()
static u8 findEndpointOut(const usb_devdesc *devdesc)
{
	for (unsigned c = 0; c < devdesc->bNumConfigurations; c++)
	{
		const usb_configurationdesc *config = &devdesc->configurations[c];
		for (unsigned i = 0; i < config->bNumInterfaces; i++)
		{
			const usb_interfacedesc *inter = &config->interfaces[i];
			for (unsigned k = 0; k < inter->bNumEndpoints; k++)
			{
				const usb_endpointdesc *ep = &inter->endpoints[k];
				bool isInt = (ep->bmAttributes & 0x03) == USB_ENDPOINT_INTERRUPT;
				bool isOut = (ep->bEndpointAddress & 0x80) == USB_ENDPOINT_OUT;
				if (isInt && isOut)
				{
					return ep->bEndpointAddress;
				}
			}
			break; // the first interface is the gamepad
		}
		break;
	}
	return 0x01; // some controllers require 0x02
}

static int openCount(void)
{
	int n = 0;
	for (int i = 0; i < XBOX360_MAX_PADS; i++)
	{
		n += pads[i].fd != 0;
	}
	return n;
}

static bool alreadyOpen(s32 deviceId)
{
	for (int i = 0; i < XBOX360_MAX_PADS; i++)
	{
		if (pads[i].fd != 0 && pads[i].deviceId == deviceId)
		{
			return true;
		}
	}
	return false;
}

static int freeSlot(void)
{
	for (int i = 0; i < XBOX360_MAX_PADS; i++)
	{
		if (pads[i].fd == 0)
		{
			return i;
		}
	}
	return -1;
}

static UsbAttachResult attach(const usb_device_entry *dev_entry, u8 dev_count)
{
	bool replug = false;

	for (int i = 0; i < dev_count; ++i)
	{
		if (!isXBOX360(dev_entry[i]) || alreadyOpen(dev_entry[i].device_id))
		{
			continue;
		}

		int slot = freeSlot();
		if (slot < 0)
		{
			break;
		}

		s32 fd;
		usb_devdesc devdesc;
		UsbOpenResult opened = UsbInput_OpenDevice(&dev_entry[i], &fd, &devdesc);
		replug |= (opened == USBINPUT_OPEN_NEEDS_REPLUG);
		if (opened != USBINPUT_OPEN_OK)
		{
			continue;
		}

		u8 endpointIn = 0x81;
		if (!isXBOX360Gamepad(devdesc, &endpointIn) || USB_SetConfiguration(fd, bConfigurationValue) < 0)
		{
			UsbInput_Discard(&fd, &devdesc);
			continue;
		}

		Pad *p = &pads[slot];
		clearPad(p);
		p->fd = fd;
		p->deviceId = dev_entry[i].device_id;
		p->endpointIn = endpointIn;
		p->endpointOut = findEndpointOut(&devdesc);
		USB_FreeDescriptors(&devdesc);
		UsbReader_Bind(&readers[slot], fd, endpointIn);
		turnOnLED(slot);
		USB_DeviceRemovalNotifyAsync(fd, &removal_cb, (void*) fd);
	}

	return UsbInput_AttachResult(openCount() > 0, replug);
}

static bool matches(const usb_device_entry *dev)
{
	return isXBOX360(*dev);
}

// Attached only once every slot is full, so a pad plugged in later still gets attach()
static bool isAttached(void)
{
	return openCount() == XBOX360_MAX_PADS;
}

static bool isConnected(void)
{
	return openCount() > 0;
}

const UsbInputDriver XBOX360_UsbDriver = { "XBOX360", &matches, &attach, &isAttached, &isConnected };

void XBOX360_ScanPads(void)
{
	for (int i = 0; i < XBOX360_MAX_PADS; i++)
	{
		Pad *p = &pads[i];
		if (p->fd == 0)
		{
			continue;
		}

		UsbReader_Start(&readers[i]);
		UsbInputButtons_Latch(&p->buttons, p->reportButtons);

		// raw 16-bit to -128..127, the same range as the other pads
		for (int s = 0; s < 4; s++)
		{
			p->sticks[s] = p->reportSticks[s] >> 8;
		}
	}
}

bool XBOX360_Connected(int chan)
{
	return chan >= 0 && chan < XBOX360_MAX_PADS && pads[chan].fd != 0;
}

u32 XBOX360_ButtonsHeld(int chan) { return XBOX360_Connected(chan) ? pads[chan].buttons.held : 0; }
u32 XBOX360_ButtonsDown(int chan) { return XBOX360_Connected(chan) ? pads[chan].buttons.down : 0; }
u32 XBOX360_ButtonsUp(int chan)   { return XBOX360_Connected(chan) ? pads[chan].buttons.up : 0; }

s16 XBOX360_lStickX(int chan) { return XBOX360_Connected(chan) ? pads[chan].sticks[0] : 0; }
s16 XBOX360_lStickY(int chan) { return XBOX360_Connected(chan) ? pads[chan].sticks[1] : 0; }
s16 XBOX360_rStickX(int chan) { return XBOX360_Connected(chan) ? pads[chan].sticks[2] : 0; }
s16 XBOX360_rStickY(int chan) { return XBOX360_Connected(chan) ? pads[chan].sticks[3] : 0; }
