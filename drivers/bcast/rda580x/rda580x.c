// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RDA5802/RDA5807 broadcast FM receiver family control logic (rda580x.h)
#include <stddef.h>
#include "rda580x.h"

#define RESET_MS		5	// soft reset pulse
#define SETTLE_MS		60	// from the configuration to the first tune: the oscillator and the tuner start up
#define BLEND_TH_DEFAULT	0x10u	// 0x07 soft blend threshold, the datasheet default
#define VOLUME_DEFAULT		8u

bool rda580x_chan(uint32_t khz, uint8_t *band, uint16_t *chan)
{
	if (khz < RDA580X_LO_KHZ || khz > RDA580X_HI_KHZ || khz % RDA580X_GRID_KHZ != 0) {
		return false;
	}
	uint32_t base = khz < RDA580X_SPLIT_KHZ ? RDA580X_LO_KHZ : RDA580X_SPLIT_KHZ;
	*band = khz < RDA580X_SPLIT_KHZ ? RDA580X_BAND_EAST : RDA580X_BAND_WORLD;
	*chan = (uint16_t)((khz - base) / RDA580X_GRID_KHZ);
	return true;
}

uint32_t rda580x_khz(uint8_t band, uint16_t chan)
{
	uint32_t base = band == RDA580X_BAND_EAST ? RDA580X_LO_KHZ : RDA580X_SPLIT_KHZ;
	return base + (uint32_t)(chan & RDA580X_READCHAN_MASK) * RDA580X_GRID_KHZ;
}

static bool wr(rda580x_t *dev, uint8_t reg, uint16_t val)
{
	dev->writes++;
	return dev->bus->write(dev->bus->ctx, reg, val);
}

void rda580x_attach(rda580x_t *dev, const rda580x_bus_t *bus, const rda580x_cfg_t *cfg)
{
	dev->bus = bus;
	dev->cfg = *cfg;
	dev->r02 = dev->r03 = dev->r04 = dev->r07 = 0;
	dev->r05 = VOLUME_DEFAULT;
	dev->band = RDA580X_BAND_WORLD;
	dev->on = false;
	dev->writes = 0;
}

bool rda580x_probe(rda580x_t *dev)
{
	uint16_t id = 0;
	return dev->bus->read(dev->bus->ctx, RDA580X_REG_CHIPID, &id) && (id >> 8) == RDA5807M_CHIP_ID;
}

bool rda580x_power(rda580x_t *dev, bool on, uint32_t khz)
{
	if (!on) {
		dev->r02 &= (uint16_t)~(RDA580X_ENABLE | RDA580X_SEEK | RDA580X_DMUTE);
		dev->on = false;
		bool off = true;
		if (dev->cfg.gpio_off != dev->cfg.gpio_on) {
			dev->r04 = (uint16_t)((dev->r04 & ~RDA580X_GPIO_MASK) | (dev->cfg.gpio_off & RDA580X_GPIO_MASK));
			off = wr(dev, RDA580X_REG_R4, dev->r04);
		}
		return wr(dev, RDA580X_REG_CTRL, dev->r02) && off;
	}
	// Audio outputs driven, muted; the board's reference clock; the datasheet's recommended tuning method
	uint16_t r02 = (uint16_t)(RDA580X_DHIZ | ((dev->cfg.clk_mode & 7u) << RDA580X_CLK_SHIFT) | RDA580X_NEW_METHOD |
		RDA580X_ENABLE);
	if (dev->cfg.rclk_direct) {
		r02 |= RDA580X_RCLK_DIRECT;
	}
	bool ok = wr(dev, RDA580X_REG_CTRL, (uint16_t)(r02 | RDA580X_SOFT_RESET));
	if (dev->bus->delay_ms != NULL) {
		dev->bus->delay_ms(RESET_MS);
	}
	dev->r02 = r02;
	ok = wr(dev, RDA580X_REG_CTRL, dev->r02) && ok;
	dev->r04 = (uint16_t)((dev->cfg.de_50us ? RDA580X_DE_50US : 0) | (dev->cfg.gpio_on & RDA580X_GPIO_MASK));
	ok = wr(dev, RDA580X_REG_R4, dev->r04) && ok;
	uint8_t th = dev->cfg.seek_th <= 15 ? dev->cfg.seek_th : 8;
	dev->r05 = (uint16_t)(RDA580X_INT_MODE | ((uint16_t)th << RDA580X_SEEKTH_SHIFT) | RDA580X_LNA_PORT2 |
		(dev->r05 & RDA580X_VOLUME_MASK));
	ok = wr(dev, RDA580X_REG_VOL, dev->r05) && ok;
	dev->r07 = (uint16_t)((BLEND_TH_DEFAULT << RDA580X_BLEND_TH_SHIFT) | RDA580X_65M_MODE | RDA580X_SOFTBLEND);
	ok = wr(dev, RDA580X_REG_R7, dev->r07) && ok;
	dev->on = ok;
	// A tune written straight after the reset is lost: the first one after power-up left static on air until a retune
	if (ok && dev->bus->delay_ms != NULL) {
		dev->bus->delay_ms(SETTLE_MS);
	}
	return ok && rda580x_tune(dev, khz);
}

bool rda580x_tune(rda580x_t *dev, uint32_t khz)
{
	uint8_t band;
	uint16_t chan;
	if (!dev->on || !rda580x_chan(khz, &band, &chan)) {
		return false;
	}
	if (dev->r02 & RDA580X_SEEK) {
		dev->r02 &= (uint16_t)~RDA580X_SEEK;	// a tune ends a seek still running
		wr(dev, RDA580X_REG_CTRL, dev->r02);
	}
	dev->band = band;
	dev->r03 = (uint16_t)(((uint16_t)chan << RDA580X_CHAN_SHIFT) | ((uint16_t)band << RDA580X_BAND_SHIFT) |
		RDA580X_SPACE_50K);
	// The channel first with TUNE low, then TUNE: the chip tunes on TUNE's rising edge, so a write that carries the
	// channel and TUNE together is missed when TUNE is still high from a tune in progress
	bool ok = wr(dev, RDA580X_REG_CHAN, dev->r03);
	return wr(dev, RDA580X_REG_CHAN, (uint16_t)(dev->r03 | RDA580X_TUNE)) && ok;
}

bool rda580x_seek(rda580x_t *dev, bool up)
{
	if (!dev->on) {
		return false;
	}
	dev->r02 &= (uint16_t)~(RDA580X_SEEKUP | RDA580X_SKMODE);	// wrap at the band edge: one round
	dev->r02 |= RDA580X_SEEK | (up ? RDA580X_SEEKUP : 0u);
	return wr(dev, RDA580X_REG_CTRL, dev->r02);
}

bool rda580x_volume(rda580x_t *dev, uint8_t level)
{
	if (level > 15) {
		level = 15;
	}
	dev->r05 = (uint16_t)((dev->r05 & ~RDA580X_VOLUME_MASK) | level);
	return !dev->on || wr(dev, RDA580X_REG_VOL, dev->r05);
}

bool rda580x_mute(rda580x_t *dev, bool mute)
{
	if (mute) {
		dev->r02 &= (uint16_t)~RDA580X_DMUTE;
	} else {
		dev->r02 |= RDA580X_DMUTE;
	}
	return !dev->on || wr(dev, RDA580X_REG_CTRL, dev->r02);	// SEEK stays set while a seek runs
}

bool rda580x_status(rda580x_t *dev, rda580x_status_t *st)
{
	uint16_t a = 0, b = 0;
	if (!dev->on || !dev->bus->read(dev->bus->ctx, RDA580X_REG_STATUS, &a) ||
	    !dev->bus->read(dev->bus->ctx, RDA580X_REG_RSSI, &b)) {
		return false;
	}
	st->khz = rda580x_khz(dev->band, (uint16_t)(a & RDA580X_READCHAN_MASK));
	st->done = (a & RDA580X_STC) != 0;
	st->seek_failed = (a & RDA580X_SF) != 0;
	st->stereo = (a & RDA580X_ST) != 0;
	st->station = (b & RDA580X_FM_TRUE) != 0;
	st->rssi = (uint8_t)(b >> RDA580X_RSSI_SHIFT);
	if (st->done && (dev->r02 & RDA580X_SEEK)) {
		// The chip cleared SEEK; the shadow follows, and keeps the channel it stopped on
		dev->r02 &= (uint16_t)~RDA580X_SEEK;
		dev->r03 = (uint16_t)((dev->r03 & ~(RDA580X_READCHAN_MASK << RDA580X_CHAN_SHIFT)) |
			((a & RDA580X_READCHAN_MASK) << RDA580X_CHAN_SHIFT));
	}
	return true;
}
