// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus RF plan: the factory calibration's numbers turned into the AT1846S's settings, as pure arithmetic so
// the host tests can check it (tests/d878uviiRfPlanTest.c).
//
// The calibration block is 0x620 bytes, kept twice on the NAND (0x02F60000 and 0x02F80000) and valid when its last
// eight bytes end 55 55 AA AA and don't start AA AA 55 55 (flash_d878uvii.c picks the copy). What this file reads:
//
//   +0x000  UHF band block, 32 bytes: +0/+1 the reference oscillator's trim, +2..+5 the power base of the four levels
//           (low to turbo), +6..+8 the deviation (voice, CTCSS, DCS), +9 the squelch base, +10/+12/+14 three front-end
//           tune points (16-bit little-endian)
//   +0x020  VHF band block, the same layout
//   +0x080  UHF baseband block, 39 bytes; +0x0C0 the VHF one
//   +0x200  UHF power flatness, one byte per MHz from 400 MHz, stride 0x80, calibrated at 460 MHz
//   +0x400  VHF power flatness, one byte per MHz from 136 MHz, stride 0x40, calibrated at 155 MHz
//   +0x500  VHF squelch flatness, 20 bytes at 2 MHz steps from 136 MHz, calibrated at 156 MHz
//   +0x520  UHF squelch flatness, 25 bytes at 5 MHz steps from 400 MHz, calibrated at 460 MHz
//
// The drive the transmitter gets is `base[level] + flatness[channel] - flatness[reference]`, scaled to the 12-bit DAC.
// The receive front end's tune value is interpolated between the three points of its band, and the squelch threshold
// moves with the same flatness idea: `base - 2 (level - 1) + flatness[reference] - flatness[channel]`.
#ifndef D878UVII_RF_PLAN_H
#define D878UVII_RF_PLAN_H

#include <stdint.h>
#include <stdbool.h>

#define RF_CAL_BYTES		0x620u
#define RF_CAL_COPY_A		0x02F60000u
#define RF_CAL_COPY_B		0x02F80000u
#define RF_CAL_MARKS		0x1FFF8u

#define RF_BLOCK_UHF		0x000u
#define RF_BLOCK_VHF		0x020u
#define RF_POWER_UHF		0x200u
#define RF_POWER_VHF		0x400u
#define RF_SQUELCH_VHF		0x500u
#define RF_SQUELCH_UHF		0x520u
#define RF_UHF_FROM_HZ		400000000u
#define RF_VHF_FROM_HZ		136000000u
#define RF_UHF_STEPS		121u	// 400..520 MHz
#define RF_VHF_STEPS		39u	// 136..174 MHz

#define RF_LEVELS		4u	// low, mid, high, turbo

// The baseband chip's per-band blocks, 39 bytes each, UHF then VHF. Its trims live in the UHF block for both bands:
// converter offsets and gains at +0..+9, the codec's three at +0x12, the demodulator gain at +0x17, the digital voice
// gains at +0x19 and +0x1B. The modulator gain word sits at +0x10 of either block, MSB first, Q16.11 (2048 = 0 dB)
#define RF_BB_UHF		0x080u
#define RF_BB_VHF		0x0C0u
// The analog voice path's ten gains: a field of its own, at 0x040, between the two 32-byte band blocks and the two
// baseband ones. They go out in ANALOG_CONFIG, the baseband's own set-up for the FM audio it carries
#define RF_BB_ANALOG_GAINS	0x040u
#define RF_BB_ANALOG_GAIN_BYTES	10u
#define RF_BB_TRIMS		RF_BB_UHF
#define RF_BB_MOD_GAIN		0x10u
#define RF_BB_CODEC_TRIMS	0x12u
#define RF_BB_DEMOD_GAIN	0x17u
#define RF_BB_DIGI_SPK		0x19u
#define RF_BB_DIGI_MIC		0x1Bu
// The burst's slot timing: eight bytes, then a marker that says the calibration wrote them
#define RF_SLOT_TIMING		0x100u
#define RF_SLOT_MARK		0x108u
#define RF_SLOT_WRITTEN		'f'
// At a level whose PA output switches rather than ramps, the slot line moves by this many steps of 41.7 us
#define RF_SLOT_LOW_POWER_SHIFT	0x14u

// Which baseband block a frequency uses: the bands split at 300 MHz, as they do everywhere else on this board
static inline uint32_t rf_bb_block(uint32_t hz)
{
	return hz >= 300000000u ? RF_BB_UHF : RF_BB_VHF;
}

// The calibration as the radio reads it: a pointer to RF_CAL_BYTES bytes, NULL when there is none
typedef struct {
	const uint8_t *b;
} rf_cal_t;

static inline uint8_t rf_cal_u8(const rf_cal_t *c, uint32_t at)
{
	return c->b[at];
}

static inline uint16_t rf_cal_u16(const rf_cal_t *c, uint32_t at)
{
	return (uint16_t)(c->b[at] | ((uint16_t)c->b[at + 1] << 8));
}

// Which band's block a frequency uses, and where it sits in that band's flatness table: 0 when out of both bands
static inline uint8_t rf_band_index(uint32_t hz, uint16_t *index)
{
	if (hz >= RF_UHF_FROM_HZ && hz < RF_UHF_FROM_HZ + RF_UHF_STEPS * 1000000u) {
		*index = (uint16_t)(hz / 1000000u - RF_UHF_FROM_HZ / 1000000u);
		return 1;
	}
	if (hz >= RF_VHF_FROM_HZ && hz < RF_VHF_FROM_HZ + RF_VHF_STEPS * 1000000u) {
		*index = (uint16_t)(hz / 1000000u - RF_VHF_FROM_HZ / 1000000u);
		return 2;
	}
	return 0;
}

// The transmitter's drive at a frequency and power level, in 12-bit DAC counts: 0 when there is no calibration for it.
// level >= RF_LEVELS is the top level
uint16_t rf_power_dac(const rf_cal_t *cal, uint32_t hz, uint8_t level);

// The receive front end's tune value, 0..0xFFF, for the tune PWM (0 when out of band or without calibration)
uint16_t rf_rx_tune(const rf_cal_t *cal, uint32_t hz);

// The squelch threshold for a level (1..15, the radio's steps): larger = a stronger carrier needed. 0 for the chip's
// own default when the frequency is out of band
int16_t rf_squelch(const rf_cal_t *cal, uint32_t hz, uint8_t level);

// The reference oscillator's trim from the UHF block, for the trim DAC
uint16_t rf_ref_trim(const rf_cal_t *cal);

#endif
