// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-d878uvii audio synthesized on the MCU and fed to the RF chip's audio input: DTMF,
// APRS's AFSK (hal_afsk.h transmit), and P25 and NXDN transmit (the soft modem's samples). TIM4 CH4 (the GD32 manual's
// TIMER3 CH3) runs PB9 as an 8-bit PWM (period 256 at the core clock, about 470 kHz), its duty the sample.
//
// DTMF: the shared sample tap's tones (drivers/audio/sample_tap) at about 26.1 kHz (a sample every 4592 core clocks):
// the sum of the two sines, the low group at 39/63 of the high group's amplitude, a twist of about 4.2 dB.
//
// AFSK and air transmit: the same sample tap writes the duty at 24 kHz, the AFSK tones
// phase continuous across the symbols, the soft modem's samples from a ring the transmit tap fills (rxtap_d878uvii.c),
// the last held when it runs dry. The radio code sets the RF chip up for its audio input pin before any starts here.
//
// FM transmit's own tones (CONFIG_FM_TX_TONES): the 1750 Hz burst, the roger beep and the tones of a signalling chain
// are single sine tones from the same generator, at the same rate and amplitude as DTMF's high group, and a Morse
// keying or a chain's pause is that tone at amplitude 0 (the carrier kept, the phase kept). The RF chip's tone
// registers (0x57, 0x59) are not involved: 0x59 is the per-band deviation word a transmission starts with.
#include "d878uvii.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"

// The sample tap is in the image when something plays through it; the beeper and the tone stop are here without it
#define TONE_TAP	(CONFIG_DTMF || CONFIG_APRS || CONFIG_AIR || CONFIG_FM_TX_TONES)
#if TONE_TAP || CONFIG_BEEP
#if TONE_TAP
#include "audio/sample_tap/sample_tap.h"
#if CONFIG_APRS
#include "aprs/afsk.h"
#endif
#endif

#define PWM_TIM_N		4u
#define PWM_TIMER		MCU_TIM(PWM_TIM_N)
#define TONE_AF			2u	// TIM4 CH4 on PB9 (the AT32's multiplexed function)
// DTMF's sample period: 0x11EF + 1 timer clocks, 26,132 Hz at 120 MHz
#define SAMPLE_CLOCKS		4592u
#define PWM_PERIOD		256u
#define AMP_HIGH		63
#define AMP_LOW			39
// The shared sample tap's rate for AFSK and the air tap's transmit
#define TAP_HZ			24000u

#if TONE_TAP
// PB9 on the PWM at the center duty, its timer running. True when it was stopped (a new sound)
static bool pwm_start(void)
{
	mcu_tim_clock_on(PWM_TIM_N);
	if (MCU_TIM_CR1(PWM_TIMER) & MCU_TIM_CR1_CEN) {
		return false;
	}
	MCU_TIM_PSC(PWM_TIMER) = 0;
	MCU_TIM_ARR(PWM_TIMER) = PWM_PERIOD - 1u;
	MCU_TIM_CCR4(PWM_TIMER) = PWM_PERIOD / 2u;
	MCU_TIM_CCMR2(PWM_TIMER) = MCU_TIM_CCMR2_OC4_PWM1 | MCU_TIM_CCMR2_OC4PE;
	MCU_TIM_CCER(PWM_TIMER) = MCU_TIM_CCER_CC4E;
	MCU_TIM_EGR(PWM_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_CR1(PWM_TIMER) = MCU_TIM_CR1_ARPE | MCU_TIM_CR1_CEN;
	mcu_pin_af(PIN_TONE, TONE_AF, false);
	return true;
}

// The sample tap's output: PB9's duty, 128 the center. gain: Q24 duty steps a sample unit
static sample_tap_out_t pwm_out(int32_t gain)
{
	sample_tap_out_t o = {
		.reg = &MCU_TIM_CCR4(PWM_TIMER), .min = 1u, .max = PWM_PERIOD - 1u, .center = PWM_PERIOD / 2u, .gain = gain,
	};
	return o;
}
#endif

#if CONFIG_DTMF
void d878uvii_dtmf_start(uint16_t low_hz, uint16_t high_hz)
{
	if (sample_tap_tx_running() && !sample_tap_tones_playing()) {
		sample_tap_tx_stop();	// DTMF takes PB9 over
	}
	pwm_start();
	// A sample unit of 256 a duty step: Q24 gain 2^16. A new digit while one sounds follows on phase continuous
	sample_tap_out_t o = pwm_out(1 << 16);
	(void)sample_tap_tones(&o, SystemCoreClock / SAMPLE_CLOCKS, low_hz, AMP_LOW, high_hz, AMP_HIGH);
}
#endif

#if CONFIG_FM_TX_TONES
// The tone playing now, 0 when none: tx_tone_key needs the frequency back after a silent step
static uint16_t tone_hz;

// FM transmit's tones: one sine on PB9 at the DTMF high group's peak. A sample unit of 256 a duty step, Q24 gain 2^16
static void tone_play(uint8_t amp)
{
	sample_tap_out_t o = pwm_out(1 << 16);

	pwm_start();
	(void)sample_tap_tones(&o, SystemCoreClock / SAMPLE_CLOCKS, tone_hz, amp, 0, 0);
}

// hal_radio_t.tx_tone: a single tone in place of the microphone, 0 for the microphone again. False while APRS or the
// air tap has PB9 (they own the ring), or the generator wouldn't start
bool d878uvii_tx_tone(uint16_t hz)
{
	if (hz == 0) {
		tone_hz = 0;
		d878uvii_tone_stop();
		return true;
	}
	if (sample_tap_tx_running() && !sample_tap_tones_playing()) {
		return false;
	}
	tone_hz = hz;
	tone_play(AMP_HIGH);
	return sample_tap_tones_playing();
}

// hal_radio_t.tx_tone_key: the same tone keyed on and off, so a gap is a silent carrier rather than the microphone
bool d878uvii_tx_tone_key(bool down)
{
	if (tone_hz == 0) {
		return false;
	}
	tone_play(down ? AMP_HIGH : 0);
	return sample_tap_tones_playing();
}
#endif

#if CONFIG_AIR
void d878uvii_air_tx_ring(uint8_t *buf, uint16_t len, uint16_t gain_q15)
{
	// gain_q15: 1/256 duty steps a sample unit, Q15 (the duty is 128 + s x gain / 2^23): Q24 duty steps, doubled
	sample_tap_out_t o = pwm_out((int32_t)gain_q15 * 2);

	sample_tap_tx_ring(&o, buf, len);
}

uint16_t d878uvii_air_tx_put(const int16_t *s, uint16_t n)
{
	return sample_tap_tx_put(s, n);
}

bool d878uvii_air_tx_start(uint32_t rate_hz)
{
	if (rate_hz == 0u || sample_tap_tx_running()) {
		return false;
	}
	pwm_start();
	return sample_tap_tx_start(rate_hz);
}

void d878uvii_air_tx_stop(void)
{
	d878uvii_tone_stop();
}
#endif

// Plain register writes (d878uvii_rf_safe calls it): the sample tap's transmit stopped, PB9 back to analog between
// tones
void d878uvii_tone_stop(void)
{
#if TONE_TAP
	sample_tap_tx_stop();
#endif
	if (!mcu_tim_clocked(PWM_TIM_N)) {
		return;
	}
	MCU_TIM_CR1(PWM_TIMER) = 0;
	MCU_TIM_CCER(PWM_TIMER) = 0;
	mcu_pin_analog(PIN_TONE);
}

#if CONFIG_APRS
// The tones' peak at the core's level 50 (its nominal deviation), in duty steps. Measured off air (UHF): 90 gave a
// 2.0 kHz peak, 108 2.34 kHz, 126 2.74 kHz, with the twist the same (no clipping). Full scale is 127, so the path tops
// out near 2.75 kHz, short of the 3 kHz aimed for (aprs.md 13): level 50 sits there and a higher level changes nothing
#define AFSK_AMP_NOMINAL	125

// hal_afsk.h transmit. The core has keyed the transmitter in FM; the RF chip goes to its audio input (the DTMF set-up),
// then the tones play from the sample tap. Bell 202 only, as the core sends
bool d878uvii_afsk_tx_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			  uint8_t level)
{
	if (sample_tap_tx_running() || nbits == 0 || baud != AFSK_BAUD || mark_hz != AFSK_MARK_HZ ||
	    space_hz != AFSK_SPACE_HZ) {
		return false;
	}
	if (!d878uvii_line_in(true)) {
		return false;
	}
	uint32_t a = (uint32_t)(level > 100u ? 100u : level) * AFSK_AMP_NOMINAL / 50u;
	// A sample unit of 256 a duty step: Q24 gain 2^16
	sample_tap_out_t o = pwm_out(1 << 16);
	pwm_start();
	if (!sample_tap_afsk(&o, TAP_HZ, tones, nbits, baud, mark_hz, space_hz, (uint8_t)(a > 127u ? 127u : a))) {
		d878uvii_tone_stop();
		d878uvii_line_in(false);
		return false;
	}
	return true;
}

bool d878uvii_afsk_tx_busy(void)
{
	return sample_tap_tx_playing();
}

void d878uvii_afsk_tx_stop(void)
{
	d878uvii_tone_stop();
	d878uvii_line_in(false);
}
#endif

#endif

// Beeps (hal_radio_t.beep_tone, BOARD_NO_PCM): PB9 a square wave at hz, its duty the level. The beeper is heard from
// its own line into the audio path, so this runs whether or not the radio transmits. level 0 with an hz keeps the tone
// running silent (beep_lead_ms)
#if CONFIG_BEEP
#define BEEP_TICKS_HZ		1000000u	// the timer's ticks: 1 us, so a period up to 65 ms (15 Hz)
// A square wave's peak duty at full level, in percent of the period: the vendor's 90/255
#define BEEP_DUTY_MAX		35u

void d878uvii_tone_beep(uint16_t hz, uint8_t level)
{
	if (hz == 0) {
		d878uvii_tone_stop();
		d878uvii_beep_amp(false);
		return;
	}
	uint32_t period = BEEP_TICKS_HZ / hz;
	if (period < 2u) {
		period = 2u;
	}
	if (period > 0x10000u) {
		period = 0x10000u;
	}
	mcu_tim_clock_on(PWM_TIM_N);
	MCU_TIM_CR1(PWM_TIMER) = 0;
	MCU_TIM_PSC(PWM_TIMER) = SystemCoreClock / BEEP_TICKS_HZ - 1u;
	MCU_TIM_ARR(PWM_TIMER) = (uint16_t)(period - 1u);
	MCU_TIM_CCR4(PWM_TIMER) = (uint16_t)((period - 1u) * level * BEEP_DUTY_MAX / (100u * 100u));
	MCU_TIM_CCMR2(PWM_TIMER) = MCU_TIM_CCMR2_OC4_PWM1 | MCU_TIM_CCMR2_OC4PE;
	MCU_TIM_CCER(PWM_TIMER) = MCU_TIM_CCER_CC4E;
	MCU_TIM_EGR(PWM_TIMER) = MCU_TIM_EGR_UG;
	d878uvii_beep_amp(true);
	MCU_TIM_CR1(PWM_TIMER) = MCU_TIM_CR1_ARPE | MCU_TIM_CR1_CEN;
	mcu_pin_af(PIN_TONE, TONE_AF, false);
}
#endif
