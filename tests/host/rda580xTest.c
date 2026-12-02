// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RDA5802/5807 broadcast receiver driver (drivers/bcast/rda580x) against a simulated register file that behaves as
// the datasheets describe (soft reset, TUNE / SEEK cleared by the chip with STC set some polls later, seek wrapping the
// band once, stations by frequency): first on a register-level bus, then through the bit-banged I2C master
// (drivers/bus/i2c_gpio) and a pin-level I2C slave model of both chips' modes - random access at 0x11 with a chip ID
// (RDA5807M) and sequential 0x02-0x07 / 0x0A-0x0B frames at 0x10 with no ID (RDA5802N) - last as the board's
// hal_bcast_t (rda580x_hal)
#include <stdio.h>
#include <string.h>
#include "bcast/rda580x/rda580x.h"
#include "bus/i2c_gpio/i2c_gpio.h"
#include "bcast/rda580x/rda580x_hal.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- the chip model ----
#define MAX_ST 4
static struct {
	uint16_t reg[0x10];
	uint16_t chip_id;
	uint16_t readchan;
	bool stc, sf;
	int pending;		// status reads until STC (a tune or seek is running)
	uint16_t result_chan;	// where it ends
	bool result_sf;
	uint32_t st_khz[MAX_ST];	// stations
	bool st_stereo[MAX_ST];
	uint8_t st_rssi;
	int writes, resets, tunes;
	uint16_t log_reg[32], log_val[32];
	int nlog;
	bool bus_fail;
} chip;

static uint8_t band_of(void) { return (uint8_t)((chip.reg[3] >> 2) & 3u); }
static uint32_t khz_of(uint16_t ch) { return rda580x_khz(band_of(), ch); }
static int station_at(uint32_t khz)
{
	for (int i = 0; i < MAX_ST; i++) {
		if (chip.st_khz[i] != 0 && chip.st_khz[i] == khz) {
			return i;
		}
	}
	return -1;
}

static void chip_reset(void)
{
	memset(&chip, 0, sizeof(chip));
	chip.chip_id = 0x5804;
	chip.st_rssi = 40;
}

static void chip_write(uint8_t r, uint16_t v)
{
	chip.writes++;
	if (chip.nlog < 32) {
		chip.log_reg[chip.nlog] = r;
		chip.log_val[chip.nlog++] = v;
	}
	if (r >= 0x10) {
		return;
	}
	if (r == 2 && (v & RDA580X_SOFT_RESET)) {
		chip.resets++;
		memset(chip.reg, 0, sizeof(chip.reg));
	}
	bool seeking = (chip.reg[2] & RDA580X_SEEK) != 0 && chip.pending > 0;
	chip.reg[r] = v;
	if (!(chip.reg[2] & RDA580X_ENABLE)) {
		return;
	}
	if (r == 3 && (v & RDA580X_TUNE)) {
		chip.tunes++;
		chip.reg[3] &= (uint16_t)~RDA580X_TUNE;	// cleared by the chip
		chip.stc = chip.sf = false;
		chip.pending = 2;
		chip.result_chan = (uint16_t)(v >> 6);
		chip.result_sf = false;
	}
	if (r == 2 && (v & RDA580X_SEEK) && !seeking) {
		bool up = (v & RDA580X_SEEKUP) != 0;
		uint16_t n = band_of() == RDA580X_BAND_EAST ? 220 : 641;	// channels in the band at 50 kHz
		uint16_t ch = chip.readchan;
		chip.result_sf = true;
		chip.result_chan = chip.readchan;
		for (uint16_t i = 1; i <= n; i++) {
			uint16_t c = (uint16_t)(up ? (ch + i) % n : (ch + n - i) % n);
			if (station_at(khz_of(c)) >= 0) {
				chip.result_chan = c;
				chip.result_sf = false;
				break;
			}
		}
		chip.stc = chip.sf = false;
		chip.pending = 3;
	}
}

static uint16_t chip_read(uint8_t r)
{
	if (r == 0) {
		return chip.chip_id;
	}
	if (r == 0x0A) {
		if (chip.pending > 0 && --chip.pending == 0) {
			chip.readchan = chip.result_chan;
			chip.sf = chip.result_sf;
			chip.stc = true;
			chip.reg[2] &= (uint16_t)~RDA580X_SEEK;	// cleared by the chip
		}
		int s = station_at(khz_of(chip.readchan));
		return (uint16_t)((chip.stc ? RDA580X_STC : 0) | (chip.sf ? RDA580X_SF : 0) |
			(s >= 0 && chip.st_stereo[s] ? RDA580X_ST : 0) | chip.readchan);
	}
	if (r == 0x0B) {
		int s = station_at(khz_of(chip.readchan));
		return (uint16_t)(((s >= 0 ? chip.st_rssi : 10u) << 9) | (s >= 0 ? RDA580X_FM_TRUE : 0) | RDA580X_FM_READY);
	}
	return r < 0x10 ? chip.reg[r] : 0;
}

// ---- register-level bus ----
static bool b_write(void *ctx, uint8_t reg, uint16_t val)
{
	(void)ctx;
	if (chip.bus_fail) {
		return false;
	}
	chip_write(reg, val);
	return true;
}
static bool b_read(void *ctx, uint8_t reg, uint16_t *val)
{
	(void)ctx;
	if (chip.bus_fail) {
		return false;
	}
	*val = chip_read(reg);
	return true;
}
static int delays;
static void b_delay(uint32_t ms) { delays += (int)ms; }
static const rda580x_bus_t reg_bus = { b_write, b_read, b_delay, NULL };

static const rda580x_cfg_t cfg = { .clk_mode = 0, .rclk_direct = false, .de_50us = false, .seek_th = 8 };

static void poll_done(rda580x_t *d, rda580x_status_t *st)
{
	for (int i = 0; i < 10; i++) {
		CHECK(rda580x_status(d, st));
		if (st->done) {
			return;
		}
	}
}

static void test_helpers(void)
{
	uint8_t band;
	uint16_t ch;
	CHECK(rda580x_chan(87500, &band, &ch) && band == RDA580X_BAND_WORLD && ch == 230);
	CHECK(rda580x_chan(108000, &band, &ch) && band == RDA580X_BAND_WORLD && ch == 640);
	CHECK(rda580x_chan(76000, &band, &ch) && band == RDA580X_BAND_WORLD && ch == 0);
	CHECK(rda580x_chan(65000, &band, &ch) && band == RDA580X_BAND_EAST && ch == 0);
	CHECK(rda580x_chan(75950, &band, &ch) && band == RDA580X_BAND_EAST && ch == 219);
	CHECK(!rda580x_chan(64950, &band, &ch) && !rda580x_chan(108050, &band, &ch));
	CHECK(!rda580x_chan(98425, &band, &ch));	// off the 50 kHz grid
	CHECK(rda580x_khz(RDA580X_BAND_WORLD, 230) == 87500 && rda580x_khz(RDA580X_BAND_EAST, 219) == 75950);
	for (uint32_t k = 65000; k <= 108000; k += 50) {
		if (!rda580x_chan(k, &band, &ch) || rda580x_khz(band, ch) != k) {
			CHECK(!"round trip");
			break;
		}
	}
}

static void test_power_and_tune(void)
{
	rda580x_t d;
	rda580x_status_t st;
	chip_reset();
	rda580x_attach(&d, &reg_bus, &cfg);
	CHECK(rda580x_probe(&d));
	chip.chip_id = 0x1234;
	CHECK(!rda580x_probe(&d));	// another chip
	chip.chip_id = 0x5804;
	CHECK(!rda580x_tune(&d, 98500));	// not powered

	delays = 0;
	CHECK(rda580x_power(&d, true, 98500));
	CHECK(chip.resets == 1 && delays >= 5 + 60);	// the reset, then the settle time before the first tune
	CHECK(chip.log_reg[0] == 2 && (chip.log_val[0] & RDA580X_SOFT_RESET));
	uint16_t r2 = chip.reg[2];
	CHECK((r2 & RDA580X_ENABLE) && (r2 & RDA580X_DHIZ) && (r2 & RDA580X_NEW_METHOD) && !(r2 & RDA580X_SOFT_RESET));
	CHECK(!(r2 & RDA580X_DMUTE));	// powered up muted
	CHECK((chip.reg[5] & RDA580X_VOLUME_MASK) == 8 && ((chip.reg[5] >> 8) & 0xF) == 8);
	CHECK(chip.reg[7] & RDA580X_65M_MODE);
	CHECK(!(chip.reg[4] & RDA580X_DE_50US));
	// Tuned: channel (98.5 - 76) / 0.05 = 450, world band, 50 kHz spacing, TUNE cleared by the chip
	CHECK((chip.reg[3] >> 6) == 450 && ((chip.reg[3] >> 2) & 3u) == RDA580X_BAND_WORLD && (chip.reg[3] & 3u) == 2);
	CHECK(!(chip.reg[3] & RDA580X_TUNE));
	// The channel is written with TUNE low, then again with TUNE: the chip tunes on the rising edge
	CHECK(chip.nlog >= 2 && chip.log_reg[chip.nlog - 2] == 3 && chip.log_reg[chip.nlog - 1] == 3 &&
		!(chip.log_val[chip.nlog - 2] & RDA580X_TUNE) && (chip.log_val[chip.nlog - 1] & RDA580X_TUNE) &&
		(chip.log_val[chip.nlog - 2] >> 6) == (chip.log_val[chip.nlog - 1] >> 6));
	CHECK(rda580x_status(&d, &st) && !st.done);	// still tuning
	poll_done(&d, &st);
	CHECK(st.done && st.khz == 98500 && !st.station);

	// A station with stereo
	chip.st_khz[0] = 101300;
	chip.st_stereo[0] = true;
	CHECK(rda580x_tune(&d, 101300));
	poll_done(&d, &st);
	CHECK(st.khz == 101300 && st.station && st.stereo && st.rssi == 40);
	CHECK(!rda580x_tune(&d, 120000) && !rda580x_tune(&d, 98425));

	// The East European band
	CHECK(rda580x_tune(&d, 69800));
	CHECK(((chip.reg[3] >> 2) & 3u) == RDA580X_BAND_EAST && (chip.reg[3] >> 6) == 96);
	poll_done(&d, &st);
	CHECK(st.khz == 69800);

	// Volume, mute
	CHECK(rda580x_volume(&d, 3) && (chip.reg[5] & RDA580X_VOLUME_MASK) == 3);
	CHECK(rda580x_volume(&d, 40) && (chip.reg[5] & RDA580X_VOLUME_MASK) == 15);
	CHECK(rda580x_mute(&d, false) && (chip.reg[2] & RDA580X_DMUTE));
	CHECK(rda580x_mute(&d, true) && !(chip.reg[2] & RDA580X_DMUTE));

	// 50 us de-emphasis and a clock signal reference
	rda580x_cfg_t c2 = { .clk_mode = 5, .rclk_direct = true, .de_50us = true, .seek_th = 20 };
	chip_reset();
	rda580x_attach(&d, &reg_bus, &c2);
	CHECK(rda580x_power(&d, true, 87500));
	CHECK(((chip.reg[2] >> 4) & 7u) == 5 && (chip.reg[2] & RDA580X_RCLK_DIRECT) && (chip.reg[4] & RDA580X_DE_50US));
	CHECK(((chip.reg[5] >> 8) & 0xF) == 8);	// out-of-range threshold: the default

	// Off
	CHECK(rda580x_power(&d, false, 0) && !(chip.reg[2] & RDA580X_ENABLE));
	CHECK(!rda580x_status(&d, &st) && !rda580x_seek(&d, true));
	CHECK((chip.reg[4] & RDA580X_GPIO_MASK) == 0);	// no GPIO set-up: the pins stay high impedance

	// A board that switches with GPIO1: low while on (beside the de-emphasis), high once powered down
	rda580x_cfg_t c3 = { .seek_th = 8, .de_50us = true, .gpio_on = RDA580X_GPIO1_LOW, .gpio_off = RDA580X_GPIO1_HIGH };
	chip_reset();
	rda580x_attach(&d, &reg_bus, &c3);
	CHECK(rda580x_power(&d, true, 98500));
	CHECK((chip.reg[4] & RDA580X_GPIO_MASK) == RDA580X_GPIO1_LOW && (chip.reg[4] & RDA580X_DE_50US));
	CHECK(rda580x_power(&d, false, 0) && (chip.reg[4] & RDA580X_GPIO_MASK) == RDA580X_GPIO1_HIGH &&
	      (chip.reg[4] & RDA580X_DE_50US) && !(chip.reg[2] & RDA580X_ENABLE));

	// A bus that fails
	chip_reset();
	rda580x_attach(&d, &reg_bus, &cfg);
	chip.bus_fail = true;
	CHECK(!rda580x_probe(&d) && !rda580x_power(&d, true, 98500));
}

static void test_seek(void)
{
	rda580x_t d;
	rda580x_status_t st;
	chip_reset();
	chip.st_khz[0] = 89100;
	chip.st_khz[1] = 101300;
	rda580x_attach(&d, &reg_bus, &cfg);
	CHECK(rda580x_power(&d, true, 87500));
	poll_done(&d, &st);

	CHECK(rda580x_seek(&d, true));
	CHECK((chip.reg[2] & RDA580X_SEEK) && (chip.reg[2] & RDA580X_SEEKUP) && !(chip.reg[2] & RDA580X_SKMODE));
	CHECK(rda580x_status(&d, &st) && !st.done);
	// A mute change during the seek keeps it running (SEEK stays set in the write)
	CHECK(rda580x_mute(&d, false) && (chip.log_val[chip.nlog - 1] & RDA580X_SEEK));
	poll_done(&d, &st);
	CHECK(st.done && !st.seek_failed && st.khz == 89100 && st.station);
	CHECK(!(d.r02 & RDA580X_SEEK) && (d.r03 >> 6) == (89100 - 76000) / 50);	// the shadows follow the chip
	CHECK(rda580x_mute(&d, true) && !(chip.log_val[chip.nlog - 1] & RDA580X_SEEK));	// no new seek

	CHECK(rda580x_seek(&d, true));
	poll_done(&d, &st);
	CHECK(st.khz == 101300);
	CHECK(rda580x_seek(&d, true));	// wraps round the band
	poll_done(&d, &st);
	CHECK(st.khz == 89100);
	CHECK(rda580x_seek(&d, false));	// down from 89.1 wraps to 101.3
	CHECK(!(chip.reg[2] & RDA580X_SEEKUP));
	poll_done(&d, &st);
	CHECK(st.khz == 101300);

	// Nothing in the band: seek failed, back where it started
	chip.st_khz[0] = chip.st_khz[1] = 0;
	CHECK(rda580x_seek(&d, true));
	poll_done(&d, &st);
	CHECK(st.done && st.seek_failed && st.khz == 101300);

	// A tune during a seek stops the seek first
	chip.st_khz[0] = 95000;
	CHECK(rda580x_seek(&d, true));
	CHECK(rda580x_tune(&d, 90000) && !(d.r02 & RDA580X_SEEK));
}

// ---- pin-level I2C slave in front of the chip model (random access at 0x11, sequential frames at 0x10) ----
enum { S_IDLE, S_ADDR, S_REG, S_WDATA, S_RDATA, S_IGNORE };
static struct {
	bool scl, sda_m, sda_s;		// master drives, slave drives (open drain: the line is low if either pulls)
	int state;
	int bitn;
	uint8_t sh;
	uint8_t reg;
	uint8_t wbuf[2];
	int widx;
	uint8_t tx;
	int ridx;
	bool master_ack;
	uint8_t addr;			// the slave's address
	bool seq;			// the RDA5802N: no register byte, writes start at 0x02, reads at 0x0A
	int starts, stops, nacks;
} pin;

static bool line(void) { return pin.sda_m && pin.sda_s; }

static void load_tx(void)
{
	uint16_t v = chip_read(pin.reg);
	pin.tx = pin.ridx == 0 ? (uint8_t)(v >> 8) : (uint8_t)v;
}

static void byte_in(bool *ack)
{
	*ack = true;
	switch (pin.state) {
	case S_ADDR:
		if ((pin.sh >> 1) != pin.addr) {
			*ack = false;
			pin.state = S_IGNORE;
		} else {
			pin.state = (pin.sh & 1u) ? S_RDATA : S_REG;
			pin.ridx = 0;
			if (pin.seq && (pin.sh & 1u)) {
				pin.reg = 0x0A;	// the read frame starts at the status registers
			}
		}
		break;
	case S_REG:
		if (pin.seq) {
			pin.reg = 0x02;	// the write frame starts at the control register: this byte is the first data byte
			pin.wbuf[0] = pin.sh;
			pin.widx = 1;
		} else {
			pin.reg = pin.sh;
			pin.widx = 0;
		}
		pin.state = S_WDATA;
		break;
	case S_WDATA:
		pin.wbuf[pin.widx++] = pin.sh;
		if (pin.widx == 2) {
			chip_write(pin.reg, (uint16_t)((pin.wbuf[0] << 8) | pin.wbuf[1]));
			pin.reg++;
			pin.widx = 0;
		}
		break;
	default:
		*ack = false;
		break;
	}
	if (!*ack) {
		pin.nacks++;
	}
}

static void edge(bool scl, bool sda_m)
{
	bool old_scl = pin.scl, old_line = line();
	pin.scl = scl;
	pin.sda_m = sda_m;
	bool nl = line();
	if (old_scl && scl && old_line != nl) {
		if (!nl) {	// START (or repeated START)
			pin.starts++;
			pin.state = S_ADDR;
			pin.bitn = 0;
			pin.sh = 0;
			pin.sda_s = true;
		} else {	// STOP
			pin.stops++;
			pin.state = S_IDLE;
			pin.sda_s = true;
		}
		return;
	}
	if (pin.state == S_IDLE || pin.state == S_IGNORE) {
		return;
	}
	bool rising = !old_scl && scl, falling = old_scl && !scl;
	if (pin.state == S_RDATA) {
		if (pin.bitn == 10) {	// our ACK of the address: the first bit goes out when SCL falls
			if (falling) {
				load_tx();
				pin.bitn = 0;
				pin.sda_s = (pin.tx & 0x80u) != 0;
			}
			return;
		}
		if (rising) {
			if (pin.bitn < 8) {
				pin.bitn++;
			} else if (pin.bitn == 8) {
				pin.master_ack = !line();
				pin.bitn = 9;
			}
		} else if (falling) {
			if (pin.bitn < 8) {
				pin.sda_s = ((pin.tx >> (7 - pin.bitn)) & 1u) != 0;
			} else if (pin.bitn == 8) {
				pin.sda_s = true;	// the master's ACK slot
			} else if (pin.master_ack) {
				pin.ridx++;
				if (pin.ridx == 2) {
					pin.ridx = 0;
					pin.reg++;
				}
				load_tx();
				pin.bitn = 0;
				pin.sda_s = (pin.tx & 0x80u) != 0;
			} else {
				pin.sda_s = true;
				pin.state = S_IGNORE;	// NACK: wait for STOP
			}
		}
		return;
	}
	// Receiving: address, register, data
	if (rising && pin.bitn < 8) {
		pin.sh = (uint8_t)((pin.sh << 1) | (nl ? 1u : 0u));
		pin.bitn++;
	} else if (falling && pin.bitn == 8) {
		bool ack;
		byte_in(&ack);
		pin.sda_s = !ack;
		pin.bitn = pin.state == S_RDATA ? 10 : 9;
		if (!ack) {
			pin.state = S_IGNORE;
			pin.sda_s = true;
		}
	} else if (falling && pin.bitn == 9) {
		pin.sda_s = true;
		pin.bitn = 0;
		pin.sh = 0;
	}
}

static void p_scl(bool high) { edge(high, pin.sda_m); }
static void p_sda(bool high) { edge(pin.scl, high); }
static bool p_sda_in(void) { return line(); }
static void p_delay(uint32_t us) { (void)us; }
static const i2c_gpio_t gpio = { p_scl, p_sda, p_sda_in, p_delay, 5 };

static bool g_write(void *ctx, uint8_t reg, uint16_t val)
{
	(void)ctx;
	uint8_t b[3] = { reg, (uint8_t)(val >> 8), (uint8_t)val };
	return i2c_gpio_write(&gpio, RDA5807M_I2C_ADDR, b, 3);
}
static bool g_read(void *ctx, uint8_t reg, uint16_t *val)
{
	(void)ctx;
	uint8_t r[2];
	if (!i2c_gpio_write_read(&gpio, RDA5807M_I2C_ADDR, &reg, 1, r, 2)) {
		return false;
	}
	*val = (uint16_t)((r[0] << 8) | r[1]);
	return true;
}
static const rda580x_bus_t gpio_bus = { g_write, g_read, NULL, NULL };

static void test_i2c_gpio(void)
{
	chip_reset();
	memset(&pin, 0, sizeof(pin));
	pin.scl = pin.sda_m = pin.sda_s = true;
	pin.addr = RDA5807M_I2C_ADDR;

	// One register write: START, address, register, two bytes, STOP
	uint8_t w[3] = { 0x05, 0x88, 0x8F };
	CHECK(i2c_gpio_write(&gpio, RDA5807M_I2C_ADDR, w, 3));
	CHECK(chip.reg[5] == 0x888F && pin.starts == 1 && pin.stops == 1 && pin.nacks == 0);
	// A read with a repeated START
	uint16_t v = 0;
	CHECK(g_read(NULL, 0x00, &v) && v == 0x5804 && pin.starts == 3 && pin.stops == 2);
	CHECK(g_read(NULL, 0x05, &v) && v == 0x888F);
	// Nobody at another address: NACK, false, the bus left idle
	CHECK(!i2c_gpio_write(&gpio, 0x10, w, 3));
	CHECK(pin.nacks == 1 && pin.state == S_IDLE && pin.scl && line());
	uint8_t r[2];
	CHECK(!i2c_gpio_write_read(&gpio, 0x60, &w[0], 1, r, 2));
	// Recovery leaves the bus idle
	i2c_gpio_recover(&gpio);
	CHECK(pin.scl && line() && pin.state == S_IDLE);

	// The whole driver over the pins
	rda580x_t d;
	rda580x_status_t st;
	chip.st_khz[0] = 104700;
	rda580x_attach(&d, &gpio_bus, &cfg);
	CHECK(rda580x_probe(&d));
	CHECK(rda580x_power(&d, true, 100000));
	CHECK((chip.reg[2] & RDA580X_ENABLE) && (chip.reg[3] >> 6) == 480);
	CHECK(rda580x_seek(&d, true));
	poll_done(&d, &st);
	CHECK(st.done && st.khz == 104700 && st.station);
	CHECK(pin.nacks == 2);	// only the two deliberate ones
}

// ---- the board interface (rda580x_hal) ----
static struct {
	bool enabled, path;
	int enables, delays_ms;
} brd;
static void h_enable(bool on) { brd.enabled = on; brd.enables++; }
static void h_path(bool on) { brd.path = on; }
static void h_delay(uint32_t ms) { brd.delays_ms += (int)ms; }
static const rda580x_hal_cfg_t hal_cfg = {
	.bus = &gpio, .delay_ms = h_delay, .enable = h_enable, .audio_path = h_path, .cfg = { .seek_th = 8 },
	.start_khz = 100000,
};

static void test_hal(void)
{
	chip_reset();
	memset(&pin, 0, sizeof(pin));
	memset(&brd, 0, sizeof(brd));
	pin.scl = pin.sda_m = pin.sda_s = true;
	pin.addr = RDA5807M_I2C_ADDR;
	chip.st_khz[0] = 104700;
	chip.st_stereo[0] = true;
	rda580x_hal_init(&hal_cfg, RDA580X_RDA5807M);
	const hal_bcast_t *h = &rda580x_hal;
	CHECK(h->lo_khz == 65000 && h->hi_khz == 108000 && h->grid_khz == 50);

	bcast_status_t st;
	CHECK(!h->status(&st));		// not powered
	// The chip is probed after the enable line goes active, then powered up on the first frequency
	CHECK(h->power(true));
	CHECK(brd.enabled && (chip.reg[2] & RDA580X_ENABLE) && (chip.reg[3] >> 6) == 480);
	CHECK(brd.delays_ms > 0);	// the reset time was waited out through the board's delay
	h->volume(11);
	CHECK((chip.reg[5] & RDA580X_VOLUME_MASK) == 11);
	// Audio goes to the speaker path and unmutes the chip; off does both the other way
	h->audio(true);
	CHECK(brd.path && (chip.reg[2] & RDA580X_DMUTE));
	h->audio(false);
	CHECK(!brd.path && !(chip.reg[2] & RDA580X_DMUTE));

	// A tune runs until the chip says it is done
	CHECK(h->tune(104700));
	CHECK(h->status(&st) && st.tuning);
	for (int i = 0; i < 8 && st.tuning; i++) {
		CHECK(h->status(&st));
	}
	CHECK(!st.tuning && st.khz == 104700 && st.station && st.stereo);
	// A seek ends on a station and the next power-up comes back to it
	CHECK(h->tune(90000));
	CHECK(h->seek(true));
	st.tuning = true;
	for (int i = 0; i < 12 && (st.tuning || st.khz != 104700); i++) {
		CHECK(h->status(&st));
	}
	CHECK(st.khz == 104700 && !st.tuning);
	CHECK(h->power(false) && !brd.enabled && !brd.path);
	CHECK(!h->status(&st));
	CHECK(h->power(true) && (chip.reg[3] >> 6) == (uint16_t)((104700 - 76000) / 50));

	// Audio asked for while the chip is off stays off
	CHECK(h->power(false));
	h->audio(true);
	CHECK(!brd.path);

	// No chip: power-up fails and the enable line is released again
	chip.chip_id = 0;
	CHECK(!h->power(true));
	CHECK(!brd.enabled);
}

// ---- the RDA5802N: sequential frames at 0x10 ----
static void poll_hal(const hal_bcast_t *h, bcast_status_t *st)
{
	st->tuning = true;
	for (int i = 0; i < 10 && st->tuning; i++) {
		CHECK(h->status(st));
	}
}

static void test_rda5802n_hal(void)
{
	chip_reset();
	memset(&pin, 0, sizeof(pin));
	memset(&brd, 0, sizeof(brd));
	pin.scl = pin.sda_m = pin.sda_s = true;
	pin.addr = RDA5802N_I2C_ADDR;
	pin.seq = true;
	chip.st_khz[0] = 91800;
	chip.st_khz[1] = 101300;
	chip.st_stereo[1] = true;

	rda580x_hal_init(&hal_cfg, RDA580X_RDA5802N);
	const hal_bcast_t *h = &rda580x_hal;
	CHECK(rda580x_tuner_present());	// no chip ID: the status registers answer for it

	bcast_status_t st;
	CHECK(!h->status(&st));
	// Power-up soft-resets, then programs and tunes to the start frequency, all in sequential frames
	CHECK(h->power(true) && brd.enabled);
	CHECK(chip.resets == 1 && (chip.reg[2] & RDA580X_ENABLE) && (chip.reg[2] & RDA580X_DHIZ));
	CHECK((chip.reg[3] >> 6) == 480 && (chip.reg[3] & 3u) == 2 && (chip.reg[5] & RDA580X_VOLUME_MASK) == 8 &&
	      (chip.reg[7] & RDA580X_65M_MODE));
	CHECK(pin.nacks == 0);	// every frame was acknowledged
	// The frames are 0x02-0x07 out and 0x0A-0x0B back: other registers are refused before the bus
	uint16_t v = 0;
	CHECK(!rda5802n_i2c_bus.write(NULL, 0x08, 0));
	CHECK(!rda5802n_i2c_bus.read(NULL, RDA580X_REG_CTRL, &v));
	// A read is the address alone - START, 0x21, four bytes, STOP - with no write phase in front of it
	uint8_t frame[4];
	int starts = pin.starts, stops = pin.stops, nacks = pin.nacks;
	CHECK(i2c_gpio_read(&gpio, RDA5802N_I2C_ADDR, frame, sizeof(frame)));
	CHECK(pin.starts == starts + 1 && pin.stops == stops + 1 && pin.nacks == nacks);
	// Nobody at another address: NACK, false, the bus left idle
	CHECK(!i2c_gpio_read(&gpio, 0x60, frame, sizeof(frame)));
	CHECK(pin.nacks == nacks + 1 && pin.scl && line() && pin.state == S_IDLE);
	poll_hal(h, &st);
	CHECK(!st.tuning && st.khz == 100000 && !st.station);

	// A tune to a station the simulated chip knows
	CHECK(h->tune(91800));
	poll_hal(h, &st);
	CHECK(!st.tuning && st.khz == 91800 && st.station && !st.stereo);
	// A volume change re-sends the control register with it (not a lone 0x05 frame)
	h->volume(3);
	CHECK((chip.reg[5] & RDA580X_VOLUME_MASK) == 3 && (chip.reg[2] & RDA580X_ENABLE));

	// A later frame must not replay TUNE: a volume change re-sends the control registers but is not a retune
	int tunes = chip.tunes;
	h->volume(4);
	CHECK(chip.tunes == tunes && (chip.reg[5] & RDA580X_VOLUME_MASK) == 4 && (chip.reg[2] & RDA580X_ENABLE));

	// A seek runs in the band and ends on the next station
	CHECK(h->seek(true));
	for (int i = 0; i < 12 && (st.tuning || st.khz != 101300); i++) {
		CHECK(h->status(&st));
	}
	CHECK(!st.tuning && st.khz == 101300 && st.stereo);

	// Audio goes to the speaker path and unmutes the chip, and the other way back
	h->audio(true);
	CHECK(brd.path && (chip.reg[2] & RDA580X_DMUTE));
	h->audio(false);
	CHECK(!brd.path && !(chip.reg[2] & RDA580X_DMUTE));

	// Off restores the enable line and takes the audio path down; the chip then stops answering
	CHECK(h->power(false) && !brd.enabled && !brd.path && !(chip.reg[2] & RDA580X_ENABLE));
	CHECK(!h->status(&st));

	// Nothing at 0x10: no presence, and power-up gives up and releases the enable line
	pin.addr = RDA5807M_I2C_ADDR;
	CHECK(!rda580x_tuner_present());
	CHECK(!h->power(true) && !brd.enabled);
}

int main(void)
{
	test_helpers();
	test_power_and_tune();
	test_seek();
	test_i2c_gpio();
	test_hal();
	test_rda5802n_hal();
	printf("# rda580xTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}
