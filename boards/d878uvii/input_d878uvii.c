// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus keys and encoder.
//
// The keypad and the LCD share PE7..PE14: the panel's eight data lines are the keypad's eight rows. The scan drives one
// row low at a time with the panel deselected and reads the three column lines (PC5, PB1, PB2, pulled up; PB2 is wired
// to rows 0 and 1 only), then puts the rows back as inputs; every display write and every scan takes one lock
// (d878uvii_bus_lock), so a byte on the bus is never cut by a row drive. PF3, the top key, closes the third column on
// its own: it reads on PB2 with every row high, which is why the scan checks it before the rows and skips the third
// column while it is down. The map is the one a live capture of the radio gave (docs/spec/hardware-d878uvii.md 3.2).
//
// PTT and the side keys are pins of their own, pull-ups holding them high: PA10, PE1 and PA14. PA14 is the debug port's
// clock pin, which board_early_init gives up (mcu_swd_release) since the radio uses it as a key; after that the only way
// back into the MCU is the bootloader. The encoder's lines are PC8 and PC9, sampled on every edge of either (EXTI 8 and
// 9), two steps to a click with the lines resting level. Debouncing is the core's, as on every board.
#include "d878uvii.h"
#include "pins.h"
#include "mcu_io.h"
#include "config.h"
#include "hal_time.h"
#include "input/quadrature/quadrature.h"

#define ENC_LINES	((1u << 8) | (1u << 9))	// EXTI 8 and 9: PC8, PC9
#define ROW_US		5u			// the columns settle within 5 us of the row going low
#define ROWS		8u

static quad_dec_t enc;
static int32_t enc_taken;

// The key each (row, column) closes, KEY_NONE for a cell with no key: column 0 is PC5, 1 PB1, 2 PB2. KEY_NONE is not a
// key: KEY_0 is 0, which is why the map may not use 0 for "no key here" (the 0 key was invisible while it did)
#define KEY_NONE	0xFFu

static const uint8_t key_at[ROWS][3] = {
	{ KEY_1, KEY_MENU, KEY_P1 },
	{ KEY_2, KEY_UP, KEY_P2 },
	{ KEY_3, KEY_DOWN, KEY_NONE },
	{ KEY_4, KEY_7, KEY_NONE },
	{ KEY_5, KEY_8, KEY_NONE },
	{ KEY_6, KEY_9, KEY_NONE },
	{ KEY_0, KEY_HASH, KEY_NONE },
	{ KEY_STAR, KEY_EXIT, KEY_NONE },
};

static uint8_t enc_ab(void)
{
	return QUAD_AB(mcu_pin_read(PIN_ENC_A), mcu_pin_read(PIN_ENC_B));
}

void MCU_EXTI9_5_HANDLER(void)
{
	mcu_exti_clear(ENC_LINES);
	quad_sample(&enc, enc_ab());
}

static void init(void)
{
	mcu_pin_in(PIN_KEY_COL0, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_COL1, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_COL2, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_ROW_PORT, KEY_ROW_MASK, MCU_PULL_NONE);
	mcu_pin_in(PIN_PTT, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_PF1, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_PF2, MCU_PULL_UP);
	mcu_pin_in(PIN_ENC_A, MCU_PULL_UP);
	mcu_pin_in(PIN_ENC_B, MCU_PULL_UP);
	// Two steps to a click, resting where the lines are level
	quad_init(&enc, 2, QUAD_REST_EQUAL, enc_ab());
	mcu_exti_route(GPIOC, 8);
	mcu_exti_route(GPIOC, 9);
	mcu_exti_both_edges(ENC_LINES);
	mcu_exti_clear(ENC_LINES);
	mcu_exti_enable(ENC_LINES);
	NVIC_SetPriority(MCU_EXTI9_5_IRQn, 6);
	NVIC_EnableIRQ(MCU_EXTI9_5_IRQn);
}

// The matrix's keys, under the bus lock and with the panel deselected
static uint32_t matrix_scan(void)
{
	uint32_t m = 0;
	d878uvii_bus_lock();
	mcu_pin_write(PIN_LCD_CS, true);
	mcu_pin_in(PIN_KEY_ROW_PORT, KEY_ROW_MASK, MCU_PULL_NONE);
	// PF3 closes the third column with no row low: it is checked first, and while it is down that column says nothing
	bool pf3 = !mcu_pin_read(PIN_KEY_COL2);
	const uint8_t columns = pf3 ? 2u : 3u;
	for (uint8_t row = 0; row < ROWS; row++) {
		uint16_t bit = (uint16_t)(1u << (KEY_ROW_SHIFT + row));
		mcu_pin_out(PIN_KEY_ROW_PORT, bit, false, false);
		hal_delay_us(ROW_US);
		for (uint8_t col = 0; col < columns; col++) {
			bool down = col == 0 ? !mcu_pin_read(PIN_KEY_COL0) :
				    col == 1 ? !mcu_pin_read(PIN_KEY_COL1) : !mcu_pin_read(PIN_KEY_COL2);
			if (down && key_at[row][col] != KEY_NONE) {
				m |= 1u << key_at[row][col];
			}
		}
		mcu_pin_in(PIN_KEY_ROW_PORT, bit, MCU_PULL_NONE);
	}
	// The rows back as inputs: the panel drives them, and nothing here fights its writes between scans
	mcu_pin_in(PIN_KEY_ROW_PORT, KEY_ROW_MASK, MCU_PULL_NONE);
	d878uvii_bus_unlock();
	if (pf3) {
		m |= 1u << KEY_PF3;
	}
	return m;
}

static uint32_t scan(void)
{
	uint32_t m = matrix_scan();
	if (!mcu_pin_read(PIN_PTT)) {
		m |= 1u << KEY_PTT;
	}
	if (!mcu_pin_read(PIN_KEY_PF1)) {
		m |= 1u << KEY_PF1;
	}
	if (!mcu_pin_read(PIN_KEY_PF2)) {
		m |= 1u << KEY_PF2;
	}
#if CONFIG_BT_PTT
	m |= d878uvii_bt_scan();
#endif
	return m;
}

static int8_t encoder(void)
{
	int32_t d = quad_take(&enc, &enc_taken);
	return (int8_t)(d > INT8_MAX ? INT8_MAX : d < INT8_MIN ? INT8_MIN : d);
}

static void encoder_stats(hal_encoder_stats_t *st)
{
	st->detents = enc.detents;
	st->transitions = enc.transitions;
	st->illegal = enc.illegal;
	st->reversals = enc.reversals;
	st->steps_per_detent = enc.steps;
}

const hal_input_t d878uvii_input = {
	.init = init,
	.scan = scan,
	.encoder = encoder,
	.encoder_stats = encoder_stats,
#if CONFIG_BT_PTT
	.bt_stats = d878uvii_bt_stats,
	.bt_enable = d878uvii_bt_enable,
#endif
};
