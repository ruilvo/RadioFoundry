// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An RDA5802N or RDA5807M as hal_bcast_t (rda580x_hal.h)
#include "rda580x_hal.h"

#define SETTLE_POLLS		40	// at most 40 x 5 ms for the power-up tune to finish
#define SETTLE_POLL_MS		5

static const rda580x_hal_cfg_t *wiring;
static rda580x_t dev;
static bool (*chip_present)(void);
static uint32_t last_khz;
static bool tune_pending;	// the tune that came with the power-up may still be running

static void reg_delay(uint32_t ms)
{
	if (wiring->delay_ms != NULL) {
		wiring->delay_ms(ms);
	}
}

// --- RDA5807M: random access, the register in every transfer ---
// A write is register, high byte, low byte; a read sends the register and then reads two
static bool reg_write(void *ctx, uint8_t reg, uint16_t val)
{
	(void)ctx;
	const uint8_t w[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
	return i2c_gpio_write(wiring->bus, RDA5807M_I2C_ADDR, w, sizeof(w));
}

static bool reg_read(void *ctx, uint8_t reg, uint16_t *val)
{
	(void)ctx;
	uint8_t r[2];
	if (!i2c_gpio_write_read(wiring->bus, RDA5807M_I2C_ADDR, &reg, 1, r, sizeof(r))) {
		return false;
	}
	*val = (uint16_t)(((uint16_t)r[0] << 8) | r[1]);
	return true;
}

const rda580x_bus_t rda5807m_i2c_bus = { reg_write, reg_read, reg_delay, NULL };

// --- RDA5802N: a sequential frame, no register address in the transfer ---
// A write starts at 0x02 and takes the registers in order, so each change re-sends 0x02-0x07 - the one device's own
// shadows (one tuner per radio); a read starts at 0x0A and returns 0x0A and 0x0B, two bytes each (RDA5802N datasheet,
// "Control Interface")
#define SEQ_FIRST	0x02u
#define SEQ_COUNT	6u	// 0x02-0x07
#define SEQ_READ	4u	// 0x0A and 0x0B

static bool seq_write(void *ctx, uint8_t reg, uint16_t val)
{
	(void)ctx;
	if (reg < SEQ_FIRST || reg >= SEQ_FIRST + SEQ_COUNT) {
		return false;
	}
	uint16_t img[SEQ_COUNT] = { dev.r02, dev.r03, dev.r04, dev.r05, 0, dev.r07 };
	img[reg - SEQ_FIRST] = val;	// dev->r03 never keeps TUNE, so the frame does not replay it
	uint8_t b[SEQ_COUNT * 2];
	for (unsigned i = 0; i < SEQ_COUNT; i++) {
		b[2 * i] = (uint8_t)(img[i] >> 8);
		b[2 * i + 1] = (uint8_t)img[i];
	}
	return i2c_gpio_write(wiring->bus, RDA5802N_I2C_ADDR, b, sizeof(b));
}

static bool seq_read(void *ctx, uint8_t reg, uint16_t *val)
{
	(void)ctx;
	uint8_t r[SEQ_READ];
	if (reg != RDA580X_REG_STATUS && reg != RDA580X_REG_RSSI) {
		return false;	// the read frame carries 0x0A and 0x0B only
	}
	// The address alone starts the read - no register goes in the transfer: the chip then sends 0x0A and 0x0B
	if (!i2c_gpio_read(wiring->bus, RDA5802N_I2C_ADDR, r, sizeof(r))) {
		return false;
	}
	unsigned o = reg == RDA580X_REG_STATUS ? 0 : 2;
	*val = (uint16_t)(((uint16_t)r[o] << 8) | r[o + 1]);
	return true;
}

const rda580x_bus_t rda5802n_i2c_bus = { seq_write, seq_read, reg_delay, NULL };

// --- Presence ---
static bool present_5807m(void)
{
	uint16_t id = 0;
	return rda5807m_i2c_bus.read(NULL, RDA580X_REG_CHIPID, &id) && (id >> 8) == RDA5807M_CHIP_ID;
}

// No chip ID to read, so the status registers answer for it: an absent chip leaves its address unacknowledged, and
// a bus that still reads (another device, a short) reads all ones, which is not a status a real chip reports
static bool present_5802n(void)
{
	uint16_t a = 0xFFFF;
	return rda5802n_i2c_bus.read(NULL, RDA580X_REG_STATUS, &a) && a != 0xFFFF;
}

void rda580x_hal_init(const rda580x_hal_cfg_t *cfg, rda580x_chip_t chip)
{
	wiring = cfg;
	bool seq = chip == RDA580X_RDA5802N;
	chip_present = seq ? present_5802n : present_5807m;
	rda580x_attach(&dev, seq ? &rda5802n_i2c_bus : &rda5807m_i2c_bus, &cfg->cfg);
	last_khz = cfg->start_khz;
}

bool rda580x_tuner_present(void)
{
	return chip_present != NULL && chip_present();
}

static bool hal_power(bool on)
{
	if (on) {
		if (wiring->enable != NULL) {
			wiring->enable(true);
		}
		// A tuner left holding SDA by a reset in the middle of a transfer would never answer
		i2c_gpio_recover(wiring->bus);
		if (rda580x_tuner_present() && rda580x_power(&dev, true, last_khz)) {
			tune_pending = true;
			return true;
		}
		if (wiring->enable != NULL) {
			wiring->enable(false);
		}
		return false;
	}
	bool ok = rda580x_power(&dev, false, 0);
	if (wiring->audio_path != NULL) {
		wiring->audio_path(false);
	}
	if (wiring->enable != NULL) {
		wiring->enable(false);
	}
	return ok;
}

// A tune written while the power-up tune is still running leaves the chip on the first frequency: wait for its STC
static void settle_tune(void)
{
	rda580x_status_t s;
	for (int i = 0; tune_pending && i < SETTLE_POLLS; i++) {
		if (!rda580x_status(&dev, &s) || s.done) {
			break;
		}
		reg_delay(SETTLE_POLL_MS);
	}
	tune_pending = false;
}

static bool hal_tune(uint32_t khz)
{
	settle_tune();
	if (!rda580x_tune(&dev, khz)) {
		return false;
	}
	last_khz = khz;
	return true;
}

static bool hal_seek(bool up)
{
	return rda580x_seek(&dev, up);
}

static void hal_volume(uint8_t level)
{
	(void)rda580x_volume(&dev, level);
}

static bool hal_status(bcast_status_t *st)
{
	rda580x_status_t s;
	if (!dev.on || !rda580x_status(&dev, &s)) {
		return false;
	}
	st->khz = s.khz;
	st->tuning = !s.done;
	st->seek_failed = s.seek_failed;
	st->stereo = s.stereo;
	st->station = s.station;
	st->rssi = s.rssi;
	if (s.done) {
		last_khz = s.khz;	// a seek ends on a new frequency; power-up comes back to it
	}
	return true;
}

static void hal_audio(bool on)
{
	if (!dev.on) {
		on = false;
	}
	(void)rda580x_mute(&dev, !on);
	if (wiring->audio_path != NULL) {
		wiring->audio_path(on);
	}
}

const hal_bcast_t rda580x_hal = {
	.lo_khz = RDA580X_LO_KHZ,
	.hi_khz = RDA580X_HI_KHZ,
	.grid_khz = RDA580X_GRID_KHZ,
	.power = hal_power,
	.tune = hal_tune,
	.seek = hal_seek,
	.volume = hal_volume,
	.status = hal_status,
	.audio = hal_audio,
};
