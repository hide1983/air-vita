/*
 * DualShock 4 (Bluetooth) emulation for vita-ns-controller.
 * MIT License (same as vita-ns-controller).
 *
 * Report layouts follow the public DS4 documentation and the Linux
 * hid-playstation driver (struct dualshock4_input_report_bt).
 */
#include <string.h>

#include "ds4.h"

enum {
	HIDP_HANDSHAKE = 0x00,
	HIDP_CONTROL = 0x10,
	HIDP_GET_REPORT = 0x40,
	HIDP_SET_REPORT = 0x50,
	HIDP_GET_PROTOCOL = 0x60,
	HIDP_SET_PROTOCOL = 0x70,
	HIDP_GET_IDLE = 0x80,
	HIDP_SET_IDLE = 0x90,
	HIDP_DATA = 0xA0,
	HIDP_TYPE_INPUT = 0x01,
	HIDP_TYPE_OUTPUT = 0x02,
	HIDP_TYPE_FEATURE = 0x03,
	HIDP_RESULT_SUCCESSFUL = 0x00,
	HIDP_RESULT_ERR_INVALID_REPORT_ID = 0x02,
	HIDP_RESULT_ERR_UNSUPPORTED = 0x03,
};

/*
 * Compact descriptor (the Vita's SDP record has little room): a gamepad
 * application collection declaring every report a DS4 host uses, with
 * vendor-defined payloads.  Hosts identify the DS4 by its VID/PID and parse
 * the raw reports themselves.
 */
const uint8_t ds4_hid_report_descriptor[] = {
	0x05, 0x01,             /* Usage Page (Generic Desktop) */
	0x09, 0x05,             /* Usage (Game Pad) */
	0xa1, 0x01,             /* Collection (Application) */
	0x06, 0x00, 0xff,       /*   Usage Page (Vendor 0xFF00) */
	0x15, 0x00,             /*   Logical Minimum (0) */
	0x26, 0xff, 0x00,       /*   Logical Maximum (255) */
	0x75, 0x08,             /*   Report Size (8) */
	0x85, 0x01, 0x09, 0x20, 0x95, 0x09, 0x81, 0x02, /* in  0x01: 9  */
	0x85, 0x11, 0x09, 0x21, 0x95, 0x4d, 0x81, 0x02, /* in  0x11: 77 */
	0x85, 0x11, 0x09, 0x22, 0x91, 0x02,             /* out 0x11: 77 */
	0x85, 0x02, 0x09, 0x23, 0x95, 0x24, 0xb1, 0x02, /* feat 0x02: 36 */
	0x85, 0x05, 0x09, 0x24, 0x95, 0x28, 0xb1, 0x02, /* feat 0x05: 40 */
	0x85, 0x12, 0x09, 0x25, 0x95, 0x0f, 0xb1, 0x02, /* feat 0x12: 15 */
	0x85, 0xa3, 0x09, 0x26, 0x95, 0x30, 0xb1, 0x02, /* feat 0xA3: 48 */
	0xc0,                   /* End Collection */
};
const size_t ds4_hid_report_descriptor_size = sizeof(ds4_hid_report_descriptor);

uint32_t ds4_crc32(uint32_t crc, const uint8_t *data, size_t length)
{
	crc = ~crc;
	for (size_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
	}
	return ~crc;
}

static void put_le16(uint8_t *p, int16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)((uint16_t)value >> 8);
}

static void put_le32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

/* 12-bit Switch stick value (up = high) -> 8-bit DS4 axis (up = 0) */
static uint8_t axis8(uint16_t value, int invert)
{
	uint8_t v = (uint8_t)(value >> 4);
	return invert ? (uint8_t)(255 - v) : v;
}

static uint8_t dpad_hat(uint8_t left)
{
	int up = left & PROCON_LEFT_BUTTON_UP;
	int down = left & PROCON_LEFT_BUTTON_DOWN;
	int l = left & PROCON_LEFT_BUTTON_LEFT;
	int r = left & PROCON_LEFT_BUTTON_RIGHT;
	if (up && r) return 1;
	if (down && r) return 3;
	if (down && l) return 5;
	if (up && l) return 7;
	if (up) return 0;
	if (r) return 2;
	if (down) return 4;
	if (l) return 6;
	return 8;
}

/* Fill the 32-byte "common" part shared by USB and Bluetooth reports. */
static void fill_common(const ProconState *s, uint8_t counter, uint32_t time_us,
			uint8_t *c)
{
	uint8_t right = s->buttons[PROCON_BUTTON_BYTE_RIGHT];
	uint8_t shared = s->buttons[PROCON_BUTTON_BYTE_SHARED];
	uint8_t left = s->buttons[PROCON_BUTTON_BYTE_LEFT];

	memset(c, 0, 32);
	c[0] = axis8(s->lx, 0);
	c[1] = axis8(s->ly, 1);
	c[2] = axis8(s->rx, 0);
	c[3] = axis8(s->ry, 1);

	/* Vita Square/Triangle/Cross/Circle were mapped to Switch Y/X/B/A */
	uint8_t b0 = dpad_hat(left);
	if (right & PROCON_RIGHT_BUTTON_Y) b0 |= 0x10; /* Square */
	if (right & PROCON_RIGHT_BUTTON_B) b0 |= 0x20; /* Cross */
	if (right & PROCON_RIGHT_BUTTON_A) b0 |= 0x40; /* Circle */
	if (right & PROCON_RIGHT_BUTTON_X) b0 |= 0x80; /* Triangle */
	c[4] = b0;

	uint8_t b1 = 0;
	if (left & PROCON_LEFT_BUTTON_L) b1 |= 0x01;            /* L1 */
	if (right & PROCON_RIGHT_BUTTON_R) b1 |= 0x02;          /* R1 */
	if (left & PROCON_LEFT_BUTTON_ZL) b1 |= 0x04;           /* L2 */
	if (right & PROCON_RIGHT_BUTTON_ZR) b1 |= 0x08;         /* R2 */
	if (shared & PROCON_SHARED_BUTTON_MINUS) b1 |= 0x10;    /* Share */
	if (shared & PROCON_SHARED_BUTTON_PLUS) b1 |= 0x20;     /* Options */
	if (shared & PROCON_SHARED_BUTTON_L_STICK) b1 |= 0x40;  /* L3 */
	if (shared & PROCON_SHARED_BUTTON_R_STICK) b1 |= 0x80;  /* R3 */
	c[5] = b1;

	uint8_t b2 = (uint8_t)(counter << 2);
	if (shared & PROCON_SHARED_BUTTON_HOME) b2 |= 0x01;     /* PS */
	if (shared & PROCON_SHARED_BUTTON_CAPTURE) b2 |= 0x02;  /* touchpad click */
	c[6] = b2;

	c[7] = (left & PROCON_LEFT_BUTTON_ZL) ? 0xff : 0x00;    /* L2 analog */
	c[8] = (right & PROCON_RIGHT_BUTTON_ZR) ? 0xff : 0x00;  /* R2 analog */

	/* sensor timestamp, 16 bits in 16/3 us units, from the real clock: SDL
	 * and Steam use the difference between two reports to time the motion
	 * samples (a counter-based value went back to 0 every 64 reports). */
	uint16_t ts = (uint16_t)(((uint64_t)time_us * 3U) >> 4);
	c[9] = (uint8_t)ts;
	c[10] = (uint8_t)(ts >> 8);
	c[11] = 0x00;                    /* temperature */
	/* gyro x/y/z = 0, accelerometer: resting flat, 1 g on the Y axis */
	put_le16(c + 12, 0);
	put_le16(c + 14, 0);
	put_le16(c + 16, 0);
	put_le16(c + 18, 0);
	put_le16(c + 20, 8192);
	put_le16(c + 22, 0);

	/* battery: low nibble 0..10, bit 4 = cable (charging) */
	uint8_t level = s->battery_level & 0x0e;  /* Switch scale 0,2,4,6,8 */
	uint8_t capacity = (uint8_t)(level + (level >> 2)); /* -> 0..10 */
	if (capacity > 10) capacity = 10;
	c[29] = capacity | ((s->battery_level & 1U) ? 0x10 : 0x00);
}

size_t ds4_make_input(const ProconState *state, uint8_t counter,
		      uint32_t time_us, uint8_t report[DS4_INPUT_SIZE])
{
	memset(report, 0, DS4_INPUT_SIZE);
	report[0] = 0xa1;            /* HIDP DATA | INPUT */
	report[1] = 0x11;            /* report id */
	report[2] = 0xc0;            /* HID + CRC flags, as sent by a real DS4 */
	report[3] = 0x00;
	fill_common(state, (uint8_t)(counter & 0x3f), time_us, report + 4);
	/* one touch report, both points released */
	report[36] = 1;              /* num_touch_reports */
	report[37] = counter;        /* touch timestamp */
	report[38] = 0x80;           /* point 1: not touching */
	report[42] = 0x80;           /* point 2: not touching */
	/* CRC32 covers the HIDP header byte and the first 74 report bytes */
	uint32_t crc = ds4_crc32(0, report, DS4_INPUT_SIZE - 4);
	put_le32(report + DS4_INPUT_SIZE - 4, crc);
	return DS4_INPUT_SIZE;
}

/* calibration data (gyro bias 0, +/-8192 ranges, accelerometer +/-8192) */
static size_t fill_calibration(uint8_t *p, int usb_order)
{
	memset(p, 0, 34);
	/* gyro pitch/yaw/roll bias */
	put_le16(p + 0, 0);
	put_le16(p + 2, 0);
	put_le16(p + 4, 0);
	if (usb_order) {
		/* USB order: pitch+, pitch-, yaw+, yaw-, roll+, roll- */
		put_le16(p + 6, 8192);
		put_le16(p + 8, -8192);
		put_le16(p + 10, 8192);
		put_le16(p + 12, -8192);
		put_le16(p + 14, 8192);
		put_le16(p + 16, -8192);
	} else {
		/* BT order: pitch+, yaw+, roll+, pitch-, yaw-, roll- */
		put_le16(p + 6, 8192);
		put_le16(p + 8, 8192);
		put_le16(p + 10, 8192);
		put_le16(p + 12, -8192);
		put_le16(p + 14, -8192);
		put_le16(p + 16, -8192);
	}
	put_le16(p + 18, 540);   /* gyro speed + */
	put_le16(p + 20, 540);   /* gyro speed - */
	put_le16(p + 22, 8192);  /* accel x + */
	put_le16(p + 24, -8192); /* accel x - */
	put_le16(p + 26, 8192);  /* accel y + */
	put_le16(p + 28, -8192); /* accel y - */
	put_le16(p + 30, 8192);  /* accel z + */
	put_le16(p + 32, -8192); /* accel z - */
	return 34;
}

/* Build a feature report body (without HIDP header); returns its length
 * including the report id, or 0 if the id is unknown. */
static size_t feature_report(const ProconState *state, uint8_t id, uint8_t *out)
{
	switch (id) {
	case 0x02:   /* calibration (USB layout) */
		out[0] = id;
		memset(out + 1, 0, 36);
		fill_calibration(out + 1, 1);
		return 37;
	case 0x05: { /* calibration (Bluetooth layout, CRC protected) */
		out[0] = id;
		memset(out + 1, 0, 40);
		fill_calibration(out + 1, 0);
		/* CRC32 over 0xA3 + report bytes [0..36] */
		uint8_t header = 0xa3;
		uint32_t crc = ds4_crc32(0, &header, 1);
		crc = ds4_crc32(crc, out, 37);
		put_le32(out + 37, crc);
		return 41;
	}
	case 0x12:   /* pairing info: controller MAC (reversed) + host MAC */
	case 0x81: { /* MAC address (USB style) */
		out[0] = id;
		memset(out + 1, 0, 15);
		for (int i = 0; i < 6; i++)
			out[1 + i] = state->mac[5 - i];
		if (id == 0x81)
			return 7;
		out[7] = 0x08;
		out[8] = 0x25;
		out[9] = 0x00;
		return 16;
	}
	case 0xa3: { /* firmware information */
		static const char date[] = "Sep 21 2018";
		static const char time[] = "04:50:51";
		out[0] = id;
		memset(out + 1, 0, 48);
		memcpy(out + 1, date, sizeof(date) - 1);
		memcpy(out + 17, time, sizeof(time) - 1);
		out[33] = 0x01;  /* hardware version (LE16 at 33) */
		out[35] = 0x00;
		out[41] = 0x01;  /* firmware version (LE16 at 41) */
		out[42] = 0x08;
		return 49;
	}
	default:
		return 0;
	}
}

size_t ds4_handle_control(const ProconState *state, const uint8_t *message,
			  size_t length, uint8_t reply[DS4_CONTROL_REPLY_MAX])
{
	if (!message || length < 1)
		return 0;
	uint8_t header = message[0];
	uint8_t type = header & 0xf0;
	uint8_t param = header & 0x0f;

	switch (type) {
	case HIDP_GET_REPORT: {
		uint8_t report_type = param & 0x03;
		if (length < 2) {
			reply[0] = HIDP_HANDSHAKE | HIDP_RESULT_ERR_INVALID_REPORT_ID;
			return 1;
		}
		uint8_t id = message[1];
		if (report_type == HIDP_TYPE_FEATURE) {
			size_t n = feature_report(state, id, reply + 1);
			if (n) {
				reply[0] = HIDP_DATA | HIDP_TYPE_FEATURE;
				return n + 1;
			}
		} else if (report_type == HIDP_TYPE_INPUT && id == 0x11) {
			uint8_t input[DS4_INPUT_SIZE];
			ds4_make_input(state, 0, 0, input);
			size_t n = DS4_INPUT_SIZE - 1;   /* without the A1 header */
			if (n + 1 > DS4_CONTROL_REPLY_MAX)
				n = DS4_CONTROL_REPLY_MAX - 1;
			reply[0] = HIDP_DATA | HIDP_TYPE_INPUT;
			memcpy(reply + 1, input + 1, n);
			return n + 1;
		}
		reply[0] = HIDP_HANDSHAKE | HIDP_RESULT_ERR_INVALID_REPORT_ID;
		return 1;
	}
	case HIDP_SET_REPORT:
	case HIDP_SET_PROTOCOL:
	case HIDP_SET_IDLE:
		reply[0] = HIDP_HANDSHAKE | HIDP_RESULT_SUCCESSFUL;
		return 1;
	case HIDP_GET_PROTOCOL:
		reply[0] = HIDP_DATA;
		reply[1] = 0x01;   /* report protocol */
		return 2;
	case HIDP_GET_IDLE:
		reply[0] = HIDP_DATA;
		reply[1] = 0x00;
		return 2;
	case HIDP_CONTROL:
	case HIDP_HANDSHAKE:
	case HIDP_DATA:
		return 0;
	default:
		reply[0] = HIDP_HANDSHAKE | HIDP_RESULT_ERR_UNSUPPORTED;
		return 1;
	}
}
