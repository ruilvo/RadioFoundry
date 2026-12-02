// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An RDA5802N or RDA5807M as the board's hal_bcast_t: the chip driver (rda580x.h) and a bit-banged I2C bus on two GPIO
// pins (drivers/bus/i2c_gpio) behind the interface the core's broadcast receiver uses (hal_bcast.h). A board supplies
// its pins, which of the two chips it has and, if it has them, the tuner's enable line and the audio path switch; one
// tuner per radio, so the state is static. All calls come from one task.
#ifndef RDA580X_HAL_H
#define RDA580X_HAL_H

#include "hal_bcast.h"
#include "rda580x.h"
#include "bus/i2c_gpio/i2c_gpio.h"

// The two chips reach the same register file differently, which is all the driver sees of the difference
typedef enum {
	RDA580X_RDA5807M = 0,	// random access at 0x11: the register travels in the transfer, the chip ID is readable
	RDA580X_RDA5802N,	// a sequential frame at 0x10: 0x02-0x07 out, 0x0A-0x0B back, no chip ID to read
} rda580x_chip_t;

typedef struct {
	const i2c_gpio_t *bus;		// the chip's two pins; half_us 5 is 100 kHz
	void (*delay_ms)(uint32_t ms);	// the chip's reset time; may sleep
	void (*enable)(bool on);	// optional: the tuner's own enable / reset line, called before power-up and after power-down
	void (*audio_path)(bool on);	// optional: the board's switch that sends the tuner's audio to the speaker
	rda580x_cfg_t cfg;		// reference clock and de-emphasis
	uint32_t start_khz;		// the frequency the first power-up tunes to
} rda580x_hal_cfg_t;

// Select the board's wiring and its chip. cfg must stay valid. Call once, before the core uses rda580x_hal
void rda580x_hal_init(const rda580x_hal_cfg_t *cfg, rda580x_chip_t chip);

extern const hal_bcast_t rda580x_hal;

// The tuner answers on the bus: an RDA5807M reports its chip ID, an RDA5802N has none and is asked for its status
// registers instead. False before rda580x_hal_init. For a board that shows the option without powering it
bool rda580x_tuner_present(void);

// Register access over the I2C master, for hosts that want the chip without the HAL (and for tests)
extern const rda580x_bus_t rda5807m_i2c_bus;
extern const rda580x_bus_t rda5802n_i2c_bus;

#endif
