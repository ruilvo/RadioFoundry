// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RF plan's arithmetic (rf_plan.h): pure functions over the calibration block, checked by the host tests.
#include "rf_plan.h"
#include <stddef.h>

static uint16_t clamp16(uint32_t v, uint16_t hi)
{
	return (uint16_t)(v > hi ? hi : v);
}

static uint16_t interp(uint16_t a, uint16_t b, uint32_t num, uint32_t den)
{
	int32_t span = (int32_t)b - (int32_t)a;

	return (uint16_t)((int32_t)a + span * (int32_t)num / (int32_t)den);
}

uint16_t rf_power_dac(const rf_cal_t *cal, uint32_t hz, uint8_t level)
{
	uint16_t index;

	if (cal == NULL || cal->b == NULL || rf_band_index(hz, &index) == 0) {
		return 0;
	}
	if (level >= RF_LEVELS) {
		level = RF_LEVELS - 1u;
	}
	bool uhf = hz >= RF_UHF_FROM_HZ;
	uint32_t block = uhf ? RF_BLOCK_UHF : RF_BLOCK_VHF;
	uint32_t row = (uhf ? RF_POWER_UHF : RF_POWER_VHF) + (uhf ? 0x80u : 0x40u) * level;
	uint16_t ref = uhf ? 60u : 19u;
	int32_t base = rf_cal_u8(cal, block + 2u + level);
	int32_t flat = rf_cal_u8(cal, row + index);
	int32_t flat_ref = rf_cal_u8(cal, row + ref);
	int32_t value = base + flat - flat_ref;

	if (value < 0) {
		value = 0;
	}
	if (value > 255) {
		value = 255;
	}
	return (uint16_t)(value << 4);	// the DAC's top 8 bits: 0xFF0 is full scale
}

uint16_t rf_rx_tune(const rf_cal_t *cal, uint32_t hz)
{
	uint16_t index;

	if (cal == NULL || cal->b == NULL || rf_band_index(hz, &index) == 0) {
		return 0;
	}
	if (hz >= RF_UHF_FROM_HZ) {
		const uint32_t at = RF_BLOCK_UHF + 10u;
		uint16_t p0 = rf_cal_u16(cal, at);
		uint16_t p1 = rf_cal_u16(cal, at + 2u);
		uint16_t p2 = rf_cal_u16(cal, at + 4u);
		uint32_t mhz = hz / 1000000u;

		if (mhz <= 400u) {
			return clamp16(p0, 0xFFFu);
		}
		if (mhz <= 440u) {
			return clamp16(interp(p0, p1, (mhz - 400u) * 1000u, 40u * 1000u), 0xFFFu);
		}
		if (mhz <= 480u) {
			return clamp16(interp(p1, p2, (mhz - 440u) * 1000u, 40u * 1000u), 0xFFFu);
		}
		// Past the last calibration point the vendor pins the value to the top of the DAC's range
		return clamp16(interp(p2, 0x1000u, (mhz - 480u) * 1000u, 40u * 1000u), 0xFFFu);
	}
	const uint32_t at = RF_BLOCK_VHF + 10u;
	uint16_t p0 = rf_cal_u16(cal, at);
	uint16_t p1 = rf_cal_u16(cal, at + 2u);
	uint16_t p2 = rf_cal_u16(cal, at + 4u);
	uint32_t mhz = hz / 1000000u;

	if (mhz <= 136u) {
		return clamp16(p0, 0xFFFu);
	}
	if (mhz <= 155u) {
		return clamp16(interp(p0, p1, (mhz - 136u) * 1000u, 19u * 1000u), 0xFFFu);
	}
	return clamp16(interp(p1, p2, (mhz - 155u) * 1000u, 19u * 1000u), 0xFFFu);
}

int16_t rf_squelch(const rf_cal_t *cal, uint32_t hz, uint8_t level)
{
	uint16_t index;

	if (cal == NULL || cal->b == NULL || rf_band_index(hz, &index) == 0 || level == 0) {
		return 0;
	}
	if (level > 15u) {
		level = 15u;
	}
	bool uhf = hz >= RF_UHF_FROM_HZ;
	uint32_t block = uhf ? RF_BLOCK_UHF : RF_BLOCK_VHF;
	uint32_t row = uhf ? RF_SQUELCH_UHF : RF_SQUELCH_VHF;
	uint16_t seg = uhf ? (uint16_t)((hz / 1000000u - 400u) / 5u) : (uint16_t)((hz / 1000000u - 136u) / 2u);
	uint16_t ref = uhf ? 12u : 10u;
	uint16_t n = uhf ? 25u : 20u;

	if (seg >= n) {
		seg = (uint16_t)(n - 1u);
	}
	int32_t v = rf_cal_u8(cal, block + 9u) - 2 * ((int32_t)level - 1) + rf_cal_u8(cal, row + ref) -
		    rf_cal_u8(cal, row + seg);
	if (v < 0) {
		v = 0;
	}
	if (v > 255) {
		v = 255;
	}
	return (int16_t)v;
}

uint16_t rf_ref_trim(const rf_cal_t *cal)
{
	if (cal == NULL || cal->b == NULL) {
		return 0;
	}
	return (uint16_t)(rf_cal_u16(cal, RF_BLOCK_UHF) & 0x0FFFu);	// 12 bits, the trim DAC's range
}
