// SPDX-License-Identifier: BSD-2-Clause
#include <assert.h>
#include "ux_api.h"
#include "ux_host_class_hid.h"
#include "ux_host_class_hid_mouse.h"

static void motion(unsigned bits, unsigned offset, int x, int y)
{
	ULONG usages[] = {UX_HOST_CLASS_HID_MOUSE_AXIS_X, UX_HOST_CLASS_HID_MOUSE_AXIS_Y};
	UX_HOST_CLASS_HID_FIELD field = {
		.ux_host_class_hid_field_report_offset = offset,
		.ux_host_class_hid_field_report_count = 2,
		.ux_host_class_hid_field_report_size = bits,
		.ux_host_class_hid_field_value = UX_HOST_CLASS_HID_ITEM_VARIABLE | UX_HOST_CLASS_HID_ITEM_RELATIVE,
		.ux_host_class_hid_field_usages = usages
	};
	UCHAR raw[16] = {0};
	ULONG out[4] = {0};
	UX_HOST_CLASS_HID_CLIENT_REPORT report = {.ux_host_class_hid_client_report_buffer = out};
	UX_HOST_CLASS_HID_MOUSE mouse = {
		.ux_host_class_hid_mouse_x_position = INT32_MAX,
		.ux_host_class_hid_mouse_y_position = INT32_MIN
	};
	UX_HOST_CLASS_HID_CLIENT client = {.ux_host_class_hid_client_local_instance = (void *)&mouse};
	UX_HOST_CLASS_HID_REPORT_CALLBACK cb = {.ux_host_class_hid_report_callback_client = &client};
	for (unsigned i = 0; i < 2 * bits; i++) {
		unsigned pos = offset + i;
		raw[pos / 8] |= (((ULONG)(i < bits ? x : y) >> (i % bits)) & 1) << (pos % 8);
	}
	assert(_ux_host_class_hid_field_decompress(&field, raw, &report) == UX_SUCCESS);
	assert(report.ux_host_class_hid_client_report_actual_length == 4);
	for (unsigned i = 0; i < 2; i++) {
		cb.ux_host_class_hid_report_callback_usage = out[2 * i];
		cb.ux_host_class_hid_report_callback_value = out[2 * i + 1];
		_ux_host_class_hid_mouse_callback(&cb);
	}
	assert((ULONG)mouse.ux_host_class_hid_mouse_x_position - (ULONG)INT32_MAX == (ULONG)x);
	assert((ULONG)mouse.ux_host_class_hid_mouse_y_position - (ULONG)INT32_MIN == (ULONG)y);
}

int main(void)
{
	/* GM08 has four bytes before its two 16-bit axes. */
	for (int x = -32767; x <= 32767; x++)
		motion(16, 32, x, -x);
	for (int x = -127; x <= 127; x++)
		motion(8, 8, x, -x);
	motion(12, 3, -2048, 2047);
	motion(32, 0, INT32_MAX, INT32_MIN);
	return 0;
}
