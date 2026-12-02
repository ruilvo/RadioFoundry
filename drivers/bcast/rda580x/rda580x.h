// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RDA5802/RDA5807 broadcast FM receiver family: the chip's control logic, independent of the board and of the bus.
// Both chips have the same register file, from their public datasheets (RDA Microelectronics, "RDA5807M Single-Chip
// Broadcast FM Radio Tuner" rev 1.1 and "RDA5802N/NS/NM FM Tuner" rev 2.0); they differ only in how a register is
// reached, which the bus behind this driver hides (rda580x_hal.h). Register summary in
// docs/spec/airband-and-broadcast.md 4.2 and 4.3.
//
// The bus does one 16-bit register write and read. The driver keeps shadows of the writable registers (0x02-0x07) so
// each change is one bus write; a bus whose chip wants a whole frame per transfer caches them. Tune and seek only
// start the operation; rda580x_status says when it is done (STC). Not reentrant: one task.
#ifndef RDA580X_H
#define RDA580X_H

#include <stdint.h>
#include <stdbool.h>

// The two bus protocols' addresses. The RDA5807M's random access names the register in the transfer and reads any
// register, so its chip ID identifies it. The RDA5802N's transfers start at a fixed register (0x02 on a write, 0x0A
// on a read), so it has no readable chip ID and is identified by answering at all (rda580x_hal.h)
#define RDA5807M_I2C_ADDR	0x11u	// random access
#define RDA5807M_CHIP_ID	0x58u	// register 0x00 bits 15:8
#define RDA5802N_I2C_ADDR	0x10u	// sequential access

// Registers
#define RDA580X_REG_CHIPID	0x00u
#define RDA580X_REG_CTRL	0x02u
#define RDA580X_REG_CHAN	0x03u
#define RDA580X_REG_R4		0x04u
#define RDA580X_REG_VOL	0x05u
#define RDA580X_REG_R7		0x07u
#define RDA580X_REG_STATUS	0x0Au
#define RDA580X_REG_RSSI	0x0Bu

// 0x02
#define RDA580X_DHIZ		0x8000u	// audio outputs driven (0 = high impedance)
#define RDA580X_DMUTE		0x4000u	// 1 = audio on (0 = muted)
#define RDA580X_MONO		0x2000u
#define RDA580X_BASS		0x1000u
#define RDA580X_RCLK_NONCAL	0x0800u
#define RDA580X_RCLK_DIRECT	0x0400u	// reference clock fed directly (not a crystal)
#define RDA580X_SEEKUP		0x0200u
#define RDA580X_SEEK		0x0100u	// starts a seek; the chip clears it when done
#define RDA580X_SKMODE		0x0080u	// 1 = stop at the band edge, 0 = wrap
#define RDA580X_CLK_SHIFT	4	// bits 6:4, reference clock: 0 = 32.768 kHz ... (datasheet table)
#define RDA580X_NEW_METHOD	0x0004u
#define RDA580X_SOFT_RESET	0x0002u
#define RDA580X_ENABLE		0x0001u
// 0x03
#define RDA580X_CHAN_SHIFT	6	// bits 15:6
#define RDA580X_TUNE		0x0010u	// starts a tune; the chip clears it when done
#define RDA580X_BAND_SHIFT	2	// bits 3:2
#define RDA580X_SPACE_50K	0x0002u	// bits 1:0 = 10
// 0x04
#define RDA580X_DE_50US	0x0800u	// de-emphasis 50 us (0 = 75 us)
#define RDA580X_SOFTMUTE	0x0200u
#define RDA580X_GPIO_MASK	0x003Fu	// GPIO3 bits 5:4, GPIO2 3:2, GPIO1 1:0: 00 high impedance, 10 low, 11 high
#define RDA580X_GPIO1_LOW	0x0002u
#define RDA580X_GPIO1_HIGH	0x0003u
// 0x05
#define RDA580X_INT_MODE	0x8000u
#define RDA580X_SEEKTH_SHIFT	8	// bits 11:8
#define RDA580X_LNA_PORT2	0x0080u	// bits 7:6 = 10, the datasheet default input
#define RDA580X_VOLUME_MASK	0x000Fu
// 0x07
#define RDA580X_BLEND_TH_SHIFT	10	// bits 14:10
#define RDA580X_65M_MODE	0x0200u	// band 3 = 65-76 MHz (0 = 50-76 MHz)
#define RDA580X_SOFTBLEND	0x0002u
// 0x0A
#define RDA580X_STC		0x4000u	// seek / tune complete
#define RDA580X_SF		0x2000u	// seek failed
#define RDA580X_ST		0x0400u	// stereo
#define RDA580X_READCHAN_MASK	0x03FFu
// 0x0B
#define RDA580X_RSSI_SHIFT	9	// bits 15:9, logarithmic
#define RDA580X_FM_TRUE	0x0100u	// the current channel is a station
#define RDA580X_FM_READY	0x0080u

// Bands the driver uses (BAND field values) and the 50 kHz grid
enum { RDA580X_BAND_WORLD = 2, RDA580X_BAND_EAST = 3 };	// 76-108 MHz, 65-76 MHz (with RDA580X_65M_MODE)
#define RDA580X_LO_KHZ		65000u
#define RDA580X_SPLIT_KHZ	76000u
#define RDA580X_HI_KHZ		108000u
#define RDA580X_GRID_KHZ	50u

typedef struct {
	bool (*write)(void *ctx, uint8_t reg, uint16_t val);
	bool (*read)(void *ctx, uint8_t reg, uint16_t *val);
	void (*delay_ms)(uint32_t ms);
	void *ctx;
} rda580x_bus_t;

typedef struct {
	uint8_t clk_mode;	// 0x02 bits 6:4 for the board's reference clock (0 = 32.768 kHz crystal)
	bool rclk_direct;	// the reference is a clock signal, not a crystal
	bool de_50us;		// de-emphasis 50 us (Europe, most of the world) instead of 75 us (Americas)
	uint8_t seek_th;	// seek SNR threshold 0..15 (datasheet default 8)
	// The chip's GPIO pins (0x04 bits 5:0, RDA580X_GPIO_MASK) while it is on and after power-down, for a board that
	// switches something with them; 0 leaves them high impedance
	uint8_t gpio_on, gpio_off;
} rda580x_cfg_t;

typedef struct {
	const rda580x_bus_t *bus;
	rda580x_cfg_t cfg;
	uint16_t r02, r03, r04, r05, r07;	// shadows (TUNE / SEEK never kept set)
	uint8_t band;		// band of the last tune
	bool on;
	uint32_t writes;	// register writes (diagnostics)
} rda580x_t;

typedef struct {
	uint32_t khz;		// READCHAN in kHz
	bool done;		// STC
	bool seek_failed;	// SF
	bool stereo;
	bool station;		// FM_TRUE
	uint8_t rssi;		// 0..127
} rda580x_status_t;

// --- Pure helpers ---
// The band and channel number of a frequency on the 50 kHz grid; false outside 65-108 MHz or off the grid
bool rda580x_chan(uint32_t khz, uint8_t *band, uint16_t *chan);
// The frequency of a channel number in a band
uint32_t rda580x_khz(uint8_t band, uint16_t chan);

// --- Chip ---
void rda580x_attach(rda580x_t *dev, const rda580x_bus_t *bus, const rda580x_cfg_t *cfg);
// Read the chip ID: true when an RDA5807M answers (the RDA5802N has none; see rda580x_hal.h)
bool rda580x_probe(rda580x_t *dev);
// Power up (soft reset, configuration, tuned to khz, audio muted) or down
bool rda580x_power(rda580x_t *dev, bool on, uint32_t khz);
bool rda580x_tune(rda580x_t *dev, uint32_t khz);
// Seek in the band of the current frequency (65-76 or 76-108 MHz), wrapping once round it
bool rda580x_seek(rda580x_t *dev, bool up);
bool rda580x_volume(rda580x_t *dev, uint8_t level);	// 0..15
bool rda580x_mute(rda580x_t *dev, bool mute);
bool rda580x_status(rda580x_t *dev, rda580x_status_t *st);

#endif
