// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus display: 1.77" 160x128 ST7735S-class TFT on an 8-bit 8080 bus driven by GPIO:
// data on PE7-PE14, a write strobe on PB13, D/C on PB10, chip select on PB12, reset on PB11, RD held high.
//
// PB11 carries the panel revision as a strap before the panel is reset, and the two panels in the field differ in how
// their backlight answers a duty cycle (power_d878uvii.c). The strap is read twice a few milliseconds apart before the
// pin becomes an output, and the display publishes it as d878uvii_panel_variant().
//
// The data lines are the keypad's rows too, so init and every flush take the board's bus lock (d878uvii_bus_lock).
#include "d878uvii.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "display/st7735/st7735.h"

#define LCD_W		160u
#define LCD_H		128u

static bool ready;
static bool panel_variant;

bool d878uvii_panel_variant(void)
{
	return panel_variant;
}

// One byte: the data lines in one store (set and clear at once), then WR low and high. The panel takes the byte on
// WR's rising edge; WR low is held for three stores, above the 15 ns minimum at 120 MHz
static inline void put_byte(uint8_t v)
{
	mcu_port_put(LCD_DATA_PORT, (uint16_t)(v << LCD_DATA_SHIFT), (uint16_t)((uint8_t)~v << LCD_DATA_SHIFT));
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, false);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, false);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, false);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, true);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, true);
}

static void bus_begin(void)
{
	mcu_pin_write(PIN_LCD_CS, false);
}

static void bus_end(void)
{
	mcu_pin_write(PIN_LCD_CS, true);
}

static void bus_cmd(uint8_t c)
{
	mcu_pin_write(PIN_LCD_RS, false);
	put_byte(c);
	mcu_pin_write(PIN_LCD_RS, true);
}

static void bus_data(const uint8_t *d, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		put_byte(d[i]);
	}
}

static void bus_pixels(const uint16_t *px, uint32_t n, bool swap_rb)
{
	for (uint32_t i = 0; i < n; i++) {
		uint16_t v = px[i];
		if (swap_rb) {
			v = (uint16_t)((v & 0x07E0) | (v >> 11) | (v << 11));
		}
		put_byte((uint8_t)(v >> 8));
		put_byte((uint8_t)v);
	}
}

static void bus_reset(bool level)
{
	mcu_pin_write(PIN_LCD_RESET, level);
}

static const st7735_bus_t bus = {
	.begin = bus_begin,
	.end = bus_end,
	.cmd = bus_cmd,
	.data = bus_data,
	.pixels = bus_pixels,
	.reset = bus_reset,
	.delay_ms = hal_delay_ms,
};

// The panel's start-up addresses x 0..159 and y 0..127 in landscape with MADCTL 0x88 (MY | MX | BGR). The driver's type
// 0 writes 0xA0, so the exclusive bits are 0x28; the orientation has not been checked on a panel yet
static const st7735_t panel = {
	.bus = &bus,
	.type = 0,
	.madctl_xor = 0x28,
	.width = LCD_W,
	.height = LCD_H,
};

// The strap on PB11, read twice before the pin drives the panel's reset: high on both reads is one panel revision, low
// on both the other, and the two disagreeing (nothing fitted, or a floating line) reads as the common one
static bool read_panel_variant(void)
{
	uint8_t high = 0;

	mcu_pin_in(PIN_LCD_RESET, MCU_PULL_UP);
	hal_delay_ms(2);
	high += mcu_pin_read(PIN_LCD_RESET);
	hal_delay_ms(50);
	high += mcu_pin_read(PIN_LCD_RESET);
	return high == 2u;
}

static void init(void)
{
	panel_variant = read_panel_variant();
	d878uvii_bus_lock();
	mcu_pin_out(PIN_LCD_CS, true, false);
	mcu_pin_out(PIN_LCD_RS, true, false);
	mcu_pin_out(PIN_LCD_WR, true, false);
	mcu_pin_out(PIN_LCD_RD, true, false);
	mcu_pin_out(PIN_LCD_RESET, true, false);
	mcu_pin_out(LCD_DATA_PORT, LCD_DATA_MASK, false, false);
	st7735_init(&panel);
	d878uvii_bus_unlock();
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (ready) {
		d878uvii_bus_lock();
		st7735_write_rows_indexed(&panel, (const uint8_t *)fb, palette, y0, y1);
		d878uvii_bus_unlock();
	}
}

static void set_backlight(uint8_t percent)
{
	d878uvii_backlight(percent);
}

const hal_display_t d878uvii_display = {
	.width = LCD_W,
	.height = LCD_H,
	.bpp = 4,
	.inset_top = CONFIG_DISPLAY_INSET_TOP,
	.inset_bottom = CONFIG_DISPLAY_INSET_BOTTOM,
	.inset_left = CONFIG_DISPLAY_INSET_LEFT,
	.inset_right = CONFIG_DISPLAY_INSET_RIGHT,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = set_backlight,
};
