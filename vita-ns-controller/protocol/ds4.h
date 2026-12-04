#ifndef DS4_H
#define DS4_H

/*
 * DualShock 4 (Bluetooth) emulation for vita-ns-controller.
 *
 * The plugin keeps its controller state in ProconState (buttons in Switch
 * layout, 12-bit sticks).  These helpers translate that state into DS4
 * Bluetooth reports and answer the HID control-channel requests a DS4 host
 * driver (macOS, SDL/Steam, Linux) sends.
 */
#include <stddef.h>
#include <stdint.h>

#include "procon.h"

/* A1 11 + 77 bytes (73 data + CRC32) */
#define DS4_INPUT_SIZE 79
#define DS4_CONTROL_REPLY_MAX 64

/* Vendor/product reported through the Device ID (PnP) SDP record */
#define DS4_VENDOR_ID  0x054C
#define DS4_PRODUCT_ID 0x09CC

extern const uint8_t ds4_hid_report_descriptor[];
extern const size_t ds4_hid_report_descriptor_size;

uint32_t ds4_crc32(uint32_t crc, const uint8_t *data, size_t length);

/* Build "A1 11 ..." (DS4_INPUT_SIZE bytes) from the shared controller state.
 * time_us: current time (any monotonic microsecond clock), used for the
 * sensor timestamp hosts read to time the motion samples. */
size_t ds4_make_input(const ProconState *state, uint8_t counter,
		      uint32_t time_us, uint8_t report[DS4_INPUT_SIZE]);

/* Handle one message received on the HID control channel (first byte is the
 * HIDP header).  Returns the number of reply bytes written (0 = no reply). */
size_t ds4_handle_control(const ProconState *state, const uint8_t *message,
			  size_t length, uint8_t reply[DS4_CONTROL_REPLY_MAX]);

#endif
