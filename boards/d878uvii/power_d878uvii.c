// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus power, battery, volume knob, the front LEDs and the LCD backlight.
//
// The power knob is the switch: PC3 holds the supply while the radio runs and PA0 reads the knob's off position (high
// while the knob is off). Turning the knob off takes switch_on() false, the core saves, calls latch(false) and this file
// drops the hold, so the radio is off with the knob. Turning it back on powers the MCU afresh.
//
// The battery is a 4:1 divider on PC1 (ADC channel 11): 4095 counts are 13.2 V. The pack's calibration offset, which the
// factory stores, is not applied yet (docs/spec/hardware-d878uvii.md 8). The volume knob is a potentiometer on PC2
// (channel 12), not an encoder, and nothing here reports a second knob.
//
// The three front LEDs are on pins of their own: green PE3, blue PE4, red PE5. The backlight is the complementary output
// of an advanced timer channel on PB0 (the GD32 manual's TIMER7 channel 1, STM32 TIM8 channel 2), at about 7.3 kHz: the
// panel takes its duty in six steps, and which of the two stepped tables to use depends on the panel revision, which the
// display reads off PB11 before it becomes the panel's reset line (display_d878uvii.c).
#include "d878uvii.h"
#include "pins.h"
#include "mcu_io.h"
#include "config.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#if CONFIG_WATCHDOG
#include "app/watchdog.h"
#endif

#define BL_PERIOD		0x0FFFu	// 30 MHz / 4096: about 7.3 kHz
#define BL_LEVELS		6u

// The vendor's two stepped tables, 0..4096 (0 = off, 4096 = full on). One panel revision only lights above about 60 %
static const uint16_t bl_table[2][BL_LEVELS] = {
	{ 0, 40, 120, 400, 1300, 4096 },
	{ 0, 2600, 2950, 3300, 3700, 4096 },
};

#define SHUTDOWN_POLL_MS	50u
#define SHUTDOWN_WAIT_MS	200u	// the hold drops the supply within a few milliseconds; this is the longest wait

static uint16_t batt_mv;			// the smoothed reading, mV
static bool batt_read;

static void backlight_pwm_init(void)
{
	mcu_tim8_clock_on();
	MCU_TIM8_CR1 = 0;
	MCU_TIM8_PSC = 3;			// 120 MHz / 4 = 30 MHz
	MCU_TIM8_ARR = BL_PERIOD;
	MCU_TIM8_CCR2 = BL_PERIOD + 1u;		// the complementary output low: off
	MCU_TIM8_CCMR1 = MCU_TIM8_CCMR1_OC2_PWM1 | MCU_TIM8_CCMR1_OC2PE;
	MCU_TIM8_CCER = MCU_TIM8_CCER_CC2NE;
	// The advanced timer's main output enable, or the complementary output never leaves the timer: this pin stays
	// dark without it however the duty is set
	MCU_TIM8_CCHP = MCU_TIM8_CCHP_MOE;
	MCU_TIM8_EGR = MCU_TIM_EGR_UG;
	MCU_TIM8_CR1 = MCU_TIM_CR1_ARPE | MCU_TIM_CR1_CEN;
	mcu_pin_af(PIN_BACKLIGHT, 0u, false);
}

void d878uvii_backlight(uint8_t percent)
{
	uint8_t level = (uint8_t)((percent * (BL_LEVELS - 1u) + 50u) / 100u);
	uint32_t duty = bl_table[d878uvii_panel_variant() ? 1 : 0][level];

	// The pin carries the channel's complementary output, which is low while the counter is below the compare: the duty
	// asked for is the compare's complement
	MCU_TIM8_CCR2 = BL_PERIOD + 1u - duty;
}

static void init(void)
{
	mcu_pin_out(PIN_POWER_HOLD, true, false);
	mcu_pin_in(PIN_POWER_KNOB_OFF, MCU_PULL_UP);
	mcu_pin_analog(PIN_BATTERY);
	mcu_pin_analog(PIN_VOL);
	mcu_pin_out(PIN_LED_GREEN, false, false);
	mcu_pin_out(PIN_LED_BLUE, false, false);
	mcu_pin_out(PIN_LED_RED, false, false);
	mcu_pin_out(PIN_SPK_AMP, false, false);
	mcu_pin_out(PIN_AUDIO_ROUTE, false, false);
	backlight_pwm_init();
	d878uvii_backlight(0);
	mcu_adc_init();
}

// The radio off: the transmitter down first, then everything the panel and the amplifier drive, then the hold
static void latch(bool on)
{
	if (on) {
		mcu_pin_write(PIN_POWER_HOLD, true);
		return;
	}
	board_rf_safe();
	// The daughterboard's module and the GPS are on switched rails that would otherwise ride the falling supply down
	// (the GPS's is the RF chip's GPIO2, and the module's PA1 is the daughterboard's own). Both commands are plain
	// register and pin writes, safe here
#if CONFIG_BT_PTT
	d878uvii_bt_power_off();
#endif
#if CONFIG_GPS
	d878uvii_gps_power(false);
#endif
	d878uvii_backlight(0);
	mcu_pin_write(PIN_LED_GREEN, false);
	mcu_pin_write(PIN_LED_BLUE, false);
	mcu_pin_write(PIN_LED_RED, false);
	mcu_pin_write(PIN_SPK_AMP, false);
	mcu_pin_write(PIN_POWER_HOLD, false);
	// The supply falls within a few milliseconds. Should it not (a bench supply or the USB port holding it up), the
	// core still sees the radio as off: nothing here returns
	for (;;) {
#if CONFIG_WATCHDOG
		watchdog_kick(hal_millis());
#endif
		hal_delay_ms(SHUTDOWN_POLL_MS);
#if CONFIG_WATCHDOG
		watchdog_kick(hal_millis());
#endif
		hal_delay_ms(SHUTDOWN_POLL_MS);
	}
}

// The smoothed pack voltage: eight readings at a time, so a transmit burst or a charger's ripple doesn't move the icon
static uint16_t battery_mv(void)
{
	uint32_t sum = 0;
	for (uint8_t i = 0; i < 8u; i++) {
		sum += mcu_adc_read(ADC_BATTERY);
	}
	uint32_t mv = sum * 13200u / (4095u * 8u);
	if (!batt_read) {
		batt_mv = (uint16_t)mv;
		batt_read = true;
	} else {
		batt_mv = (uint16_t)(((int32_t)batt_mv * 3 + (int32_t)mv) / 4);
	}
	return batt_mv;
}

// 2S Li-ion, resting voltage to charge (per cell 4.10 V full .. 3.20 V empty, doubled)
static const struct { uint16_t mv; uint8_t pct; } curve[] = {
	{ 6400, 0 }, { 6800, 4 }, { 7000, 10 }, { 7200, 22 }, { 7400, 42 },
	{ 7600, 60 }, { 7800, 75 }, { 8000, 88 }, { 8200, 100 },
};

static uint8_t battery_pct(void)
{
	uint32_t mv = battery_mv();
	const uint32_t n = sizeof(curve) / sizeof(curve[0]);

	if (mv <= curve[0].mv) {
		return 0;
	}
	for (uint32_t i = 1; i < n; i++) {
		if (mv < curve[i].mv) {
			uint32_t span = curve[i].mv - curve[i - 1].mv;
			uint32_t rise = curve[i].pct - curve[i - 1].pct;
			return (uint8_t)(curve[i - 1].pct + (mv - curve[i - 1].mv) * rise / span);
		}
	}
	return 100;
}

// The volume potentiometer: 0..100 over the converter's whole range (the knob's end stops are the ends)
static int8_t volume(void)
{
	return (int8_t)(mcu_adc_read(ADC_VOL) * 100u / 4095u);
}

static bool switch_on(void)
{
	return !mcu_pin_read(PIN_POWER_KNOB_OFF);
}

static void led(uint8_t which, bool on)
{
	switch (which) {
	case LED_GREEN:
		mcu_pin_write(PIN_LED_GREEN, on);
		break;
	case LED_BLUE:
		mcu_pin_write(PIN_LED_BLUE, on);
		break;
	case LED_RED:
		mcu_pin_write(PIN_LED_RED, on);
		break;
	default:
		break;
	}
}

const hal_power_t d878uvii_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.switch_on = switch_on,
	.led = led,
};
