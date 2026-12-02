// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D878UVII Plus's RF plan (rf_plan.h) against a synthetic calibration block: the power DAC's base plus
// flatness, the receive front end's three-point interpolation, the squelch threshold and the reference trim, worked
// out apart from the code, at the tables' edges and outside the bands
#include <stdio.h>
#include <string.h>
#include "rf_plan.h"
#include "../rf_plan.c"	// one translation unit with its test: the host tests build no library

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t block[RF_CAL_BYTES];

// The block the tests read: 0 everywhere, then only the cells each case names
static void fill(void)
{
	memset(block, 0, sizeof(block));
	// The UHF band block: reference trim 0x1234, power bases 24/89/140/185, squelch base 0x40, tune points 100/200/300
	block[0x00] = 0x34;
	block[0x01] = 0x12;
	block[0x02] = 24;
	block[0x03] = 89;
	block[0x04] = 140;
	block[0x05] = 185;
	block[0x09] = 0x40;
	block[0x0A] = 100;
	block[0x0C] = 200;
	block[0x0E] = 300 & 0xFF;	// 300, little-endian
	block[0x0F] = 300 >> 8;
	// The VHF band block: 0x5678, bases 20/60/100/156, squelch 0x30, tune points 50/150/250
	block[0x20] = 0x78;
	block[0x21] = 0x56;
	block[0x22] = 20;
	block[0x23] = 60;
	block[0x24] = 100;
	block[0x25] = 156;
	block[0x29] = 0x30;
	block[0x2A] = 50;
	block[0x2C] = 150;
	block[0x2E] = 250;
}

// One flatness row: every cell cleared, then the cells the case names
static void row(uint32_t at, uint32_t n, const uint8_t *values)
{
	memset(&block[at], 0, n);
	for (uint32_t i = 0; i < n; i++) {
		block[at + i] = values[i];
	}
}

// The transmitter's drive: the level's base, plus the channel's flatness, minus the reference's
static void test_power(void)
{
	static const uint8_t uhf_low[121] = { 0 };
	static const uint8_t vhf_low[39] = { 0 };
	rf_cal_t cal = { block };

	fill();
	row(RF_POWER_UHF, 121, uhf_low);
	row(RF_POWER_UHF + 0x180, 121, uhf_low);
	row(RF_POWER_VHF, 39, vhf_low);
	row(RF_POWER_VHF + 0xC0, 39, vhf_low);
	block[RF_POWER_UHF + 35] = 95;	// 435 MHz
	block[RF_POWER_UHF + 0x180 + 0] = 193;	// 400 MHz, the top level's row
	block[RF_POWER_UHF + 60] = 90;	// the reference, 460 MHz, both rows
	block[RF_POWER_UHF + 0x180 + 60] = 200;
	block[RF_POWER_VHF + 0] = 90;	// 136 MHz
	block[RF_POWER_VHF + 19] = 80;	// the reference, 155 MHz
	block[RF_POWER_VHF + 38] = 70;	// 174 MHz
	block[RF_POWER_VHF + 0xC0 + 19] = 0;

	CHECK(rf_power_dac(&cal, 435062500u, 0) == 464u);	// 24 + 95 - 90 = 29, x16
	CHECK(rf_power_dac(&cal, 460000000u, 0) == 384u);	// the reference cell: the base alone
	CHECK(rf_power_dac(&cal, 400000000u, 0) == 0u);	// 24 + 0 - 90 under zero: the bottom
	CHECK(rf_power_dac(&cal, 460000000u, 2) == 2240u);	// 140, the high level's base
	CHECK(rf_power_dac(&cal, 400000000u, 3) == 2848u);	// 185 + 193 - 200
	CHECK(rf_power_dac(&cal, 460000000u, 3) == 2960u);
	CHECK(rf_power_dac(&cal, 460000000u, 9) == 2960u);	// past the top level: the top level
	CHECK(rf_power_dac(&cal, 136000000u, 0) == 480u);	// 20 + 90 - 80
	CHECK(rf_power_dac(&cal, 155000000u, 0) == 320u);
	CHECK(rf_power_dac(&cal, 174000000u, 0) == 160u);
	CHECK(rf_power_dac(&cal, 155000000u, 3) == 2496u);	// 156, the VHF top level's base
	// Outside both bands: the broadcast receiver's and nothing at all
	CHECK(rf_power_dac(&cal, 87500000u, 0) == 0u);
	CHECK(rf_power_dac(&cal, 175000000u, 0) == 0u);
	CHECK(rf_power_dac(&cal, 521000000u, 0) == 0u);
	CHECK(rf_power_dac(NULL, 435000000u, 0) == 0u);
}

// The receive front end's tune: three calibration points, straight lines between, clamped at the DAC's ends
static void test_rx_tune(void)
{
	rf_cal_t cal = { block };

	fill();
	CHECK(rf_rx_tune(&cal, 400000000u) == 100u);
	CHECK(rf_rx_tune(&cal, 420000000u) == 150u);
	CHECK(rf_rx_tune(&cal, 435062500u) == 187u);	// (35 / 40) of the first segment
	CHECK(rf_rx_tune(&cal, 440000000u) == 200u);
	CHECK(rf_rx_tune(&cal, 460000000u) == 250u);
	CHECK(rf_rx_tune(&cal, 480000000u) == 300u);
	CHECK(rf_rx_tune(&cal, 500000000u) == 2198u);	// toward the top of the range
	CHECK(rf_rx_tune(&cal, 520000000u) == 0xFFFu);	// pinned at the top
	CHECK(rf_rx_tune(&cal, 136000000u) == 50u);
	CHECK(rf_rx_tune(&cal, 145500000u) == 97u);	// (9 / 19) of the first segment
	CHECK(rf_rx_tune(&cal, 155000000u) == 150u);
	CHECK(rf_rx_tune(&cal, 170000000u) == 228u);	// (15 / 19) of the second
	CHECK(rf_rx_tune(&cal, 174000000u) == 250u);
	CHECK(rf_rx_tune(&cal, 300000000u) == 0u);
	CHECK(rf_rx_tune(NULL, 435000000u) == 0u);
}

// The squelch: the band's base, two counts per level, moved by the channel's flatness against the reference's
static void test_squelch(void)
{
	static const uint8_t uhf_flat[25] = { 0 };
	static const uint8_t vhf_flat[20] = { 0 };
	rf_cal_t cal = { block };

	fill();
	row(RF_SQUELCH_UHF, 25, uhf_flat);
	row(RF_SQUELCH_VHF, 20, vhf_flat);
	block[RF_SQUELCH_UHF + 12] = 130;	// the reference, 460 MHz
	block[RF_SQUELCH_UHF + 0] = 110;	// 400 MHz
	block[RF_SQUELCH_UHF + 9] = 125;	// 445 MHz
	block[RF_SQUELCH_VHF + 10] = 60;	// the reference, 156 MHz
	block[RF_SQUELCH_VHF + 0] = 40;		// 136 MHz
	block[RF_SQUELCH_VHF + 17] = 45;	// 170 MHz

	CHECK(rf_squelch(&cal, 400000000u, 1) == 84);	// 64 + 130 - 110
	CHECK(rf_squelch(&cal, 445000000u, 2) == 67);	// 64 - 2 + 130 - 125
	CHECK(rf_squelch(&cal, 460000000u, 1) == 64);	// the reference: the base alone
	CHECK(rf_squelch(&cal, 460000000u, 9) == 48);	// 64 - 16
	CHECK(rf_squelch(&cal, 136000000u, 1) == 68);	// 48 + 60 - 40
	CHECK(rf_squelch(&cal, 170000000u, 3) == 59);	// 48 - 4 + 60 - 45
	CHECK(rf_squelch(&cal, 400000000u, 0) == 0);	// no level, no threshold
	CHECK(rf_squelch(&cal, 900000000u, 4) == 0);
	CHECK(rf_squelch(NULL, 435000000u, 4) == 0);
}

static void test_ref_trim(void)
{
	rf_cal_t cal = { block };

	fill();
	CHECK(rf_ref_trim(&cal) == 0x234u);	// 0x1234 cut to the trim DAC's 12 bits
	CHECK(rf_ref_trim(NULL) == 0u);
}

static void test_baseband_block(void)
{
	// The bands split at 300 MHz; the modulator gain and the other trims live at fixed offsets of the block
	CHECK(rf_bb_block(400000000u) == RF_BB_UHF);
	CHECK(rf_bb_block(460000000u) == RF_BB_UHF);
	CHECK(rf_bb_block(300000000u) == RF_BB_UHF);
	CHECK(rf_bb_block(299999999u) == RF_BB_VHF);
	CHECK(rf_bb_block(136000000u) == RF_BB_VHF);
	CHECK(RF_BB_VHF == RF_BB_UHF + 0x40u);	// the two blocks are one page apart
	CHECK(RF_BB_MOD_GAIN == 0x10u);
	CHECK(RF_SLOT_MARK == RF_SLOT_TIMING + 8u);
}

int main(void)
{
	test_power();
	test_rx_tune();
	test_squelch();
	test_ref_trim();
	test_baseband_block();
	if (failures) {
		printf("d878uviiRfPlanTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("d878uviiRfPlanTest: all passed\n");
	return 0;
}
