// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus RF: the AT1846S transceiver, the PA's gates and drive DAC, the transmit power ramps, the receive front
// end's tune PWM, the audio path's switches and the RDA5802N broadcast receiver.
//
// The chain: the AT1846S tunes and demodulates (or modulates) on a bit-banged 3-wire bus on PB3/PB4/PB5; its audio goes
// through the codec the baseband owns and the speaker amplifier PA7 enables (PE0 selects the baseband's audio path); the
// PA is two gates (PE6 the bias, PC4 the supply) and the drive DAC0 on PA4. The receive front end's matching is a 12-bit
// PWM on PA6 (TIM3 channel 1) and the reference oscillator's trim is DAC1 on PA5.
//
// The transmit drive and the receive tune come from the factory calibration (rf_plan.h). A DMR transmission is keyed for
// the whole call and the PA follows the baseband's slot line PD0 per burst (sct_pa_gate.h): the delay from the line's
// rise to the PA, and from its fall to the drive going away, keep the burst's own ramp inside the PA's window.
//
// Nothing here has been checked on a radio yet: docs/spec/hardware-d878uvii.md lists what a bench run must confirm.
#include "d878uvii.h"
#include "config.h"
#include "pins.h"
#include "speaker_lines.h"
#include "mcu_io.h"
#include "hal_time.h"
#if CONFIG_DTMF
#include "hal_dtmf.h"
#endif
#include "rf_plan.h"
#include "rf/at1846s/at1846s.h"
#include "rf/rfbus/rfbus.h"
#include "modem/sct/sct_pa_gate.h"
#if CONFIG_BCAST_FM
#include "bcast/rda580x/rda580x_hal.h"
#endif
#include "FreeRTOS.h"
#include "task.h"

// ---- The AT1846S on its 3-wire bus ----

static rfbus_3w_t rf_bus;
static at1846s_t rf;

static void bus_cs(bool level)
{
	mcu_pin_write(PIN_RF_SEN, level);
}

static void bus_clk(bool level)
{
	mcu_pin_write(PIN_RF_SCLK, level);
}

static void bus_data_out(bool level)
{
	mcu_pin_out(PIN_RF_SDIO, level, false);
}

static void bus_data_release(void)
{
	mcu_pin_in(PIN_RF_SDIO, MCU_PULL_NONE);
}

static bool bus_data_in(void)
{
	return mcu_pin_read(PIN_RF_SDIO);
}

// The chip's clock is a data-sheet 10 MHz at most: a microsecond a half bit is well inside it
static const rfbus_3w_pins_t rf_pins = {
	.cs = bus_cs,
	.clk = bus_clk,
	.data_out = bus_data_out,
	.data_release = bus_data_release,
	.data_in = bus_data_in,
	.delay_us = hal_delay_us,
	.delay_ms = hal_delay_ms,
};

static bool at_write(void *ctx, uint8_t reg, uint16_t val)
{
	rfbus_write((rfbus_t *)ctx, reg, val);
	return true;
}

static bool at_read(void *ctx, uint8_t reg, uint16_t *val)
{
	*val = rfbus_read((rfbus_t *)ctx, reg);
	return true;
}

static void at_delay(uint32_t ms)
{
	hal_delay_ms(ms);
}

static const at1846s_bus_t at_bus = {
	.write = at_write,
	.read = at_read,
	.ctx = &rf_bus.bus,
	.delay_ms = at_delay,
};

// The chip's register 0x05 takes a special word where a clock harmonic lands on the channel: the vendor's table has
// them at multiples of 6.5 MHz (a 26 MHz reference), where the synthesizer takes 0x8543 instead of its normal word
static const at1846s_spur_cfg_t rf_spurs = {
	.step_hz = 6500000u,
	.step_r05 = AT1846S_R05_26M,
};

// ---- The factory calibration ----

static uint8_t cal_bytes[RF_CAL_BYTES];
static rf_cal_t cal;
static char cal_copy;			// 'A', 'B' or 0 (the diagnostics page and the RF plan's source)

bool d878uvii_cal_present(void)
{
	return cal_copy != 0;
}

char d878uvii_cal_copy(uint8_t *fqca)
{
	(void)fqca;
	return cal_copy;
}

// The block's last eight bytes say whether it holds the current copy (55 55 AA AA, not superseded by AA AA 55 55); then
// the factory's first-run marker 'w' 'w' at 0x14 says it was ever written
static bool cal_read_copy(uint32_t base)
{
	static const uint8_t current[4] = { 0x55, 0x55, 0xAA, 0xAA };
	static const uint8_t gone[4] = { 0xAA, 0xAA, 0x55, 0x55 };
	uint32_t failed = 0;
	uint8_t mark[8];

	if (!d878uvii_nand_read_any(base + RF_CAL_MARKS, mark, sizeof(mark), &failed)) {
		return false;
	}
	if (mark[4] != current[0] || mark[5] != current[1] || mark[6] != current[2] || mark[7] != current[3]) {
		return false;
	}
	if (mark[0] == gone[0] && mark[1] == gone[1] && mark[2] == gone[2] && mark[3] == gone[3]) {
		return false;
	}
	if (!d878uvii_nand_read_any(base, cal_bytes, sizeof(cal_bytes), &failed)) {
		return false;
	}
	return cal_bytes[0x14] == 'w' && cal_bytes[0x15] == 'w';
}

static void cal_load(void)
{
	if (cal_read_copy(RF_CAL_COPY_A)) {
		cal_copy = 'A';
	} else if (cal_read_copy(RF_CAL_COPY_B)) {
		cal_copy = 'B';
	} else {
		cal_copy = 0;
		return;
	}
	cal.b = cal_bytes;
}

// ---- The PA ----

static volatile bool keyed;		// a transmission is keyed: the PA gates and the burst gate may switch
static uint32_t tx_hz;
static uint16_t tx_drive_word;		// the drive for this transmission, DAC counts
static uint16_t drive_override;		// tx_drive: this transmission's drive instead of its level's (0: the level's)
static bool tx_fm;			// the transmission is FM (the chip modulates it) rather than DMR
static uint8_t power_level;		// the level tx() was asked for, for tx_drive_top

static void gates_off(void)
{
	mcu_pin_write(PIN_PA_ENABLE, false);
	mcu_pin_write(PIN_TX_ENABLE, false);
	mcu_dac_write(0, 0);
}

void d878uvii_rf_safe(void)
{
	keyed = false;
	gates_off();
}

// Keying: the bias first, then the supply, then the drive (the order the PA's own data sheet asks for). Unkeying the
// other way round: the drive first, then the supply, then the bias
static void gates_key(uint16_t drive)
{
	mcu_pin_write(PIN_TX_ENABLE, true);
	mcu_pin_write(PIN_PA_ENABLE, true);
	hal_delay_us(4);
	mcu_dac_write(0, drive);
}

static void gates_unkey(void)
{
	mcu_dac_write(0, 0);
	hal_delay_us(4);
	mcu_pin_write(PIN_PA_ENABLE, false);
	mcu_pin_write(PIN_TX_ENABLE, false);
}

// ---- DMR: the PA per burst (sct_pa_gate.h, the baseband's own gate state machine) ----

#define BURST_LINE		(1u << 0)		// EXTI 0: PD0
#define BURST_TIM_N		2u			// TIM2 (the GD32 manual's TIMER1)
#define BURST_TIMER		MCU_TIM(BURST_TIM_N)
// Above the RTOS's syscall level: the handlers make no RTOS calls, and a critical section mustn't delay the PA edge
#define BURST_IRQ_PRIORITY	3

static volatile bool burst_keyed;	// the guard: from the key-up until tx_off()
static volatile uint16_t burst_dac;
static volatile uint32_t burst_count;	// rising edges while keyed (diag)
static volatile uint32_t burst_edges;	// level changes seen, never reset
static bool burst_level;
static pa_phase_t burst_phase;
static uint32_t burst_refused;		// key-ups refused with the burst line already high

static void burst_timer_stop(void)
{
	MCU_TIM_CR1(BURST_TIMER) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_SR(BURST_TIMER) = 0;
}

static void burst_timer_start(uint16_t us)
{
	MCU_TIM_CR1(BURST_TIMER) &= ~MCU_TIM_CR1_CEN;
	MCU_TIM_ARR(BURST_TIMER) = us - 1u;
	MCU_TIM_EGR(BURST_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(BURST_TIMER) = 0;
	MCU_TIM_CR1(BURST_TIMER) |= MCU_TIM_CR1_CEN;
}

// From the handlers and, with them masked, the task: plain register writes
static void burst_apply(pa_gate_t a)
{
	switch (a) {
	case PA_GATE_ON:
		mcu_dac0_put(burst_dac);
		mcu_pin_write(PIN_PA_ENABLE, true);
		break;
	case PA_GATE_DOWN:
		mcu_dac0_put(0);
		break;
	case PA_GATE_OFF:
		burst_timer_stop();
		mcu_dac0_put(0);
		mcu_pin_write(PIN_PA_ENABLE, false);
		break;
	case PA_GATE_NONE:
		break;
	}
}

static void burst_step(pa_step_t st)
{
	if (st.timer_us != 0) {
		burst_timer_start(st.timer_us);
	} else if (st.act != PA_GATE_OFF) {
		burst_timer_stop();
	}
	burst_apply(st.act);
}

void MCU_EXTI0_HANDLER(void)
{
	mcu_exti_clear(BURST_LINE);
	bool burst = mcu_pin_read(PIN_DMR_TX_BURST);
	pa_phase_t was = burst_phase;

	if (burst != burst_level) {
		burst_level = burst;
		burst_edges++;
	}
	pa_step_t st = pa_gate_edge(&burst_phase, burst_keyed, burst);

	if (burst_phase == PA_RISING && was != PA_RISING) {
		burst_count++;
	}
	if (st.act == PA_GATE_NONE && st.timer_us == 0) {
		return;		// a repeat: the running delay stays
	}
	burst_step(st);
}

void MCU_TIM2_HANDLER(void)
{
	MCU_TIM_SR(BURST_TIMER) = 0;
	burst_step(pa_gate_timer(&burst_phase, burst_keyed));
}

static void burst_init(void)
{
	mcu_pin_in(PIN_DMR_TX_BURST, MCU_PULL_UP);
	mcu_exti_route(GPIOD, 0);
	mcu_exti_disable(BURST_LINE);
	mcu_exti_both_edges(BURST_LINE);
	mcu_exti_clear(BURST_LINE);
	NVIC_SetPriority(MCU_EXTI0_IRQn, BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_EXTI0_IRQn);

	mcu_tim_clock_on(BURST_TIM_N);
	MCU_TIM_CR1(BURST_TIMER) = MCU_TIM_CR1_URS | MCU_TIM_CR1_OPM;
	MCU_TIM_PSC(BURST_TIMER) = SystemCoreClock / 1000000u - 1u;	// 1 us ticks
	MCU_TIM_ARR(BURST_TIMER) = PA_TAIL_US - 1u;
	MCU_TIM_EGR(BURST_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(BURST_TIMER) = 0;
	MCU_TIM_DIER(BURST_TIMER) = MCU_TIM_DIER_UIE;
	NVIC_SetPriority(MCU_TIM2_IRQn, BURST_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM2_IRQn);
}

static void burst_arm(uint16_t dac_word)
{
	burst_dac = dac_word;
	mcu_exti_clear(BURST_LINE);
	__disable_irq();
	burst_phase = PA_IDLE;
	burst_level = false;		// low: pa_gate_can_key() checked it
	burst_keyed = true;
	mcu_exti_enable(BURST_LINE);
	__enable_irq();
}

static void burst_disarm(void)
{
	burst_keyed = false;
	__DSB();
	mcu_exti_disable(BURST_LINE);
	mcu_exti_clear(BURST_LINE);
	__disable_irq();
	burst_phase = PA_IDLE;
	__enable_irq();
	burst_timer_stop();
	burst_apply(PA_GATE_OFF);
}

void d878uvii_pa_counts(uint32_t *bursts, uint32_t *refused)
{
	*bursts = burst_count;
	*refused = burst_refused;
}

void d878uvii_pa_counts_reset(void)
{
	__disable_irq();
	burst_count = 0;
	burst_refused = 0;
	__enable_irq();
}

uint32_t d878uvii_burst_edges(void)
{
	return burst_edges;
}

// ---- The receive front end's tune and the reference trim ----

#define TUNE_TIM_N		3u			// TIM3 (the GD32 manual's TIMER2) channel 1 on PA6
#define TUNE_TIMER		MCU_TIM(TUNE_TIM_N)
#define TUNE_PERIOD		0x0FFFu

static uint16_t rx_tune_word = 0xFFFu;
static uint16_t ref_trim_word;

static void tune_pwm_init(void)
{
	mcu_tim_clock_on(TUNE_TIM_N);
	MCU_TIM_CR1(TUNE_TIMER) = 0;
	MCU_TIM_PSC(TUNE_TIMER) = 119u;			// 1 MHz: the period is a duty in microseconds, about 244 Hz
	MCU_TIM_ARR(TUNE_TIMER) = TUNE_PERIOD;
	MCU_TIM_CCR1(TUNE_TIMER) = TUNE_PERIOD;
	MCU_TIM_CCMR1(TUNE_TIMER) = MCU_TIM_CCMR1_OC1_PWM1 | MCU_TIM_CCMR1_OC1PE;
	MCU_TIM_CCER(TUNE_TIMER) = MCU_TIM_CCER_CC1E;
	MCU_TIM_EGR(TUNE_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_CR1(TUNE_TIMER) = MCU_TIM_CR1_ARPE | MCU_TIM_CR1_CEN;
	mcu_pin_af(PIN_RX_TUNE, 0u, false);
	mcu_dac_init(1);
}

static void rx_tune(uint32_t hz)
{
	uint16_t v = rf_rx_tune(&cal, hz);

	if (v == 0) {
		v = 0xFFFu;		// no calibration for this frequency: the front end's full range
	}
	rx_tune_word = v;
	MCU_TIM_CCR1(TUNE_TIMER) = v;
}

// ---- The RF board's band path ----
//
// The transceiver's own GPIO pins switch the RF board (docs/spec/hardware-d878uvii.md 7): GPIO0 the receive front end
// above 300 MHz and GPIO4 the one below it, GPIO5 the transmit path above 300 MHz and GPIO7 the 165-300 MHz filter.
// Register 0x1F holds two bits per pin, 2 * pin, and 11 drives a pin high, 10 low; GPS power is the field pair that
// proved it on a radio. A band is therefore one pin high and the other low, and nothing else writes those fields after
// the driver's start-up table
#define PATH_SPLIT_HZ		300000000u
#define GPIO_FIELD(pin)		(3u << (2u * (pin)))
#define GPIO_HIGH		3u
#define GPIO_LOW		2u
#define GPIO_RX_ABOVE		0u	// the receive front end above 300 MHz
#define GPIO_RX_BELOW		4u	// the one below it
#define GPIO_TX_ABOVE		5u	// the transmit path above 300 MHz
#define GPIO_TX_BELOW		7u	// the 165-300 MHz transmit filter

static void band_path(uint8_t above_pin, uint8_t below_pin, bool above)
{
	uint8_t on = above ? above_pin : below_pin;
	uint8_t off = above ? below_pin : above_pin;

	at1846s_modify(&rf, 0, 0x1F, (uint16_t)~(GPIO_FIELD(above_pin) | GPIO_FIELD(below_pin)),
		       (uint16_t)((GPIO_HIGH << (2u * on)) | (GPIO_LOW << (2u * off))));
}

// Both pairs follow the frequency in use, so neither is left switching the path of the last transmission while the
// radio receives on another band
static void band_select(uint32_t hz)
{
	bool above = hz >= PATH_SPLIT_HZ;

	band_path(GPIO_RX_ABOVE, GPIO_RX_BELOW, above);
	band_path(GPIO_TX_ABOVE, GPIO_TX_BELOW, above);
}

// ---- The 878's own AT1846S settings ----

#define RF_REG(reg, val)	{ reg, val }

typedef struct {
	uint8_t reg;
	uint16_t val;
} rf_reg_t;

// The vendor's start-up table: 26 MHz reference, the audio paths, the receive audio output, volume step 9 of 15, the
// squelch detector, the pre-emphasis bypass
static const rf_reg_t startup[] = {
	RF_REG(0x04, 0x0FD0), RF_REG(0x0A, 0x4380), RF_REG(0x31, 0x0031), RF_REG(0x40, 0x0030),
	RF_REG(0x41, 0x470F), RF_REG(0x42, 0x1036), RF_REG(0x43, 0x00A9), RF_REG(0x44, 0x09F9),
	RF_REG(0x45, 0x100F), RF_REG(0x47, 0x7F2F), RF_REG(0x4F, 0x2C62), RF_REG(0x53, 0x0094),
	RF_REG(0x54, 0x2A18), RF_REG(0x55, 0x0081), RF_REG(0x57, 0x1C00), RF_REG(0x58, 0x840D),
	RF_REG(0x59, 0x0C50), RF_REG(0x5A, 0x0CDD), RF_REG(0x63, 0x3FFF),
};

// After the start-up: the chip's internal calibration, then the receiver's AGC and the modulator's set-up
static const rf_reg_t after_start[] = {
	RF_REG(0x67, 0x0000), RF_REG(0x68, 0x0000), RF_REG(0x69, 0x0000), RF_REG(0x6A, 0x0410),
	RF_REG(0x6B, 0x0000), RF_REG(0x6C, 0x0000), RF_REG(0x6D, 0x0000), RF_REG(0x6E, 0x0000),
	RF_REG(0x77, 0x2284), RF_REG(0x78, 0xD984), RF_REG(0x79, 0x1E3C),
};

// The transmit voice gain and the modulator's settings are the digital ones; receive and transmit differ in
// the IF filter, the audio path and the DAC gain
static const rf_reg_t rx_table[] = {
	RF_REG(0x0A, 0x4380), RF_REG(0x44, 0x09F9), RF_REG(0x58, 0x8085), RF_REG(0x40, 0x0030),
};

static const rf_reg_t tx_table[] = {
	RF_REG(0x0A, 0x3BA0), RF_REG(0x41, 0x070F), RF_REG(0x44, 0x09FF), RF_REG(0x58, 0x8405),
	RF_REG(0x40, 0x0030),
};

// Page 1's AGC table, the receiver's gain steps
static const rf_reg_t agc[] = {
	RF_REG(0x07, 0x020C), RF_REG(0x08, 0x0214), RF_REG(0x09, 0x030C), RF_REG(0x0A, 0x0314),
	RF_REG(0x0B, 0x0324), RF_REG(0x0C, 0x0344), RF_REG(0x0D, 0x1344), RF_REG(0x0E, 0x1B44),
	RF_REG(0x0F, 0x3F44),
};

static void rf_table(uint8_t page, const rf_reg_t *t, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		at1846s_write(&rf, page, t[i].reg, t[i].val);
	}
}

#define RF_TABLE(t)	rf_table(0, t, sizeof(t) / sizeof(t[0]))

static void rf_setup(void)
{
	// The shared driver's own start-up: the chip's reset, its register page and the base protocol
	at1846s_attach(&rf, &at_bus);
	at1846s_set_spurs(&rf, &rf_spurs);
	at1846s_init(&rf);
	// Then this radio's table, which replaces it register by register (the driver skips a write the cache already holds
	// with that value, so the table goes out with force)
	for (uint32_t i = 0; i < sizeof(startup) / sizeof(startup[0]); i++) {
		at1846s_write_force(&rf, 0, startup[i].reg, startup[i].val);
	}
	at1846s_write_force(&rf, 0, 0x30, 0x4006);
	hal_delay_ms(40);
	at1846s_write_force(&rf, 0, 0x27, 0x74A4);
	at1846s_write_force(&rf, 0, 0x27, 0x7CA4);
	hal_delay_ms(5);
	at1846s_write_force(&rf, 0, 0x27, 0x6CA4);
	hal_delay_ms(5);
	RF_TABLE(after_start);
	rf_table(1, agc, sizeof(agc) / sizeof(agc[0]));
}

// ---- hal_radio_t ----

static radio_mode_t mode_now = RADIO_MODE_FM;
static uint32_t rx_hz;
static radio_bw_t rx_bw;
static subtone_t rx_tone;
static bool rx_tone_set;
static bool audio_on;		// the core's receive audio (the channel's)
static bool bcast_on;		// the core's broadcast receiver playing
static bool beep_on;		// the core's beeper sounding, which the amplifier serves too
static bool amp_on = true;	// the volume is not zero: the amplifier's enable is up
static int8_t mic_gain_db;

// The speaker's two lines (speaker_lines.h). PA7 stays up while the radio is on and the volume is not zero, as the
// vendor's own set-up leaves it: the HM8872's switch-on is slow, so an amplifier raised for a 25 ms beep alone swallowed
// it. PE0 follows the sound, one writer for all three sources
static void spk_lines(void)
{
	d878uvii_speaker_lines_t l = d878uvii_speaker_lines(amp_on, audio_on, bcast_on, beep_on);

	mcu_pin_write(PIN_SPK_AMP, l.amp);
	mcu_pin_write(PIN_AUDIO_ROUTE, l.route);
}

static at1846s_tone_t chip_tone(uint8_t type)
{
	switch (type) {
	case TONE_CTCSS:
		return AT1846S_TONE_CTCSS;
	case TONE_DCS:
		return AT1846S_TONE_DCS;
	case TONE_DCS_INV:
		return AT1846S_TONE_DCS_INV;
	default:
		return AT1846S_TONE_NONE;
	}
}

#if CONFIG_BCAST_FM
static void bcast_delay_ms(uint32_t ms)
{
	vTaskDelay(pdMS_TO_TICKS(ms));
}

// Broadcast FM takes the speaker path the channel receiver uses, on the same two lines: the route (PE0) high and the
// enable (PA7) high. The channel's own audio is off in this view - the core keeps it off - so this may not read
// audio_on: the shared state in spk_lines() carries both
static void bcast_audio(bool on)
{
	bcast_on = on;
	spk_lines();
}

static void bcast_scl(bool high)
{
	mcu_pin_out(PIN_I2C_SCL, high, false);
}

static void bcast_sda(bool high)
{
	if (high) {
		mcu_pin_in(PIN_I2C_SDA, MCU_PULL_UP);
	} else {
		mcu_pin_out(PIN_I2C_SDA, false, false);
	}
}

static bool bcast_sda_in(void)
{
	return mcu_pin_read(PIN_I2C_SDA);
}

static const i2c_gpio_t bcast_i2c = {
	.scl = bcast_scl,
	.sda = bcast_sda,
	.sda_in = bcast_sda_in,
	.delay_us = hal_delay_us,
	.half_us = 5,
};

static const rda580x_hal_cfg_t bcast_cfg = {
	.bus = &bcast_i2c,
	.delay_ms = bcast_delay_ms,
	.audio_path = bcast_audio,
	// A 32.768 kHz crystal on the tuner's own pins, 50 us de-emphasis. This radio uses none of the tuner's GPIO pins
	.cfg = { .clk_mode = 0, .rclk_direct = false, .de_50us = true, .seek_th = 8, .gpio_on = 0, .gpio_off = 0 },
	.start_khz = 87500u,
};

static bool bcast_present;

bool d878uvii_bc_present(void)
{
	return bcast_present;
}
#endif

static void init(void)
{
	// The gates stay off first: a PA into nothing is worse than a radio that boots slowly
	gates_off();
	mcu_dac_init(0);
	mcu_pin_out(PIN_PA_ENABLE, false, false);
	mcu_pin_out(PIN_TX_ENABLE, false, false);
	// The amplifier's enable is up from here, as the vendor's set-up leaves it: its switch-on is slow (the HM8872's
	// VBYP capacitor), and a beep would be swallowed while it came up. The route stays down until there is a sound.
	amp_on = true;
	spk_lines();

	// The RF bus: the enable high (deselected), the clock low
	mcu_pin_out(PIN_RF_SEN, true, false);
	mcu_pin_out(PIN_RF_SCLK, false, false);
	mcu_pin_in(PIN_RF_SDIO, MCU_PULL_NONE);
	rfbus_3w_attach(&rf_bus, &rf_pins);
	rf_setup();

	// The reference oscillator's trim and the receive front end: the trim lands in DAC1, so it is written after the
	// PWM set-up has enabled that channel
	cal_load();
	tune_pwm_init();
	ref_trim_word = rf_ref_trim(&cal);
	mcu_dac_write(1, ref_trim_word);
	burst_init();

#if CONFIG_BCAST_FM
	// The tuner on this board's two I2C pins: an RDA5802N, which takes sequential frames and has no chip ID to read
	rda580x_hal_init(&bcast_cfg, RDA580X_RDA5802N);
	bcast_present = rda580x_tuner_present();
#endif
#if CONFIG_GPS
	// The GPS module's supply is the RF chip's, so its receive window only starts once the chip is set up: started in
	// board_init the module would still be dark through all of it
	d878uvii_gps_init();
#endif
}

static void set_mode(radio_mode_t mode)
{
	mode_now = mode;
	at1846s_set_mode(&rf, mode == RADIO_MODE_FM ? AT1846S_MODE_FM : AT1846S_MODE_DMR);
#if CONFIG_DMR
	// The baseband carries the FM audio only with its analog path selected; DMR wants its own vocoder and layer 2 back
	if (mode == RADIO_MODE_FM) {
		d878uvii_modem_analog(rx_bw != RADIO_BW_12K5);
	} else {
		d878uvii_modem_digital();
	}
#endif
}

static void apply_tone(void)
{
	if (rx_tone_set) {
		at1846s_set_rx_tone(&rf, chip_tone(rx_tone.type), rx_tone.value);
	} else {
		at1846s_set_rx_tone(&rf, AT1846S_TONE_NONE, 0);
	}
}

// The volume the knob asks for is the chip's receive volume step, reg 0x44 bits 11..8 (the vendor's receive setting
// holds step 9 of 15)
void d878uvii_radio_volume(uint8_t percent)
{
	if (percent > 100u) {
		percent = 100u;
	}
	uint16_t step = (uint16_t)((percent * 15u + 50u) / 100u);
	at1846s_modify(&rf, 0, 0x44, (uint16_t)~0x0F00u, (uint16_t)(step << 8));
}

static bool rx(uint32_t hz, radio_bw_t bw, const subtone_t *tone)
{
	// The bands the radio is sold for, plus the broadcast range the second receiver takes
	if (!((hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 520000000u))) {
		return false;
	}
	rx_hz = hz;
	rx_bw = bw;
	rx_tone_set = tone != NULL && tone->type != TONE_NONE;
	if (rx_tone_set) {
		rx_tone = *tone;
	}
	at1846s_set_state(&rf, AT1846S_STATE_IDLE);
	at1846s_set_bandwidth(&rf, bw == RADIO_BW_12K5 ? AT1846S_BW_12K5 : AT1846S_BW_25K);
	at1846s_set_mode(&rf, AT1846S_MODE_FM);
	at1846s_set_freq(&rf, hz, hz);
	band_select(hz);
	RF_TABLE(rx_table);	// the receive IF filter, audio path and DAC gain
	rx_tune(hz);
	apply_tone();
	// The squelch's noise threshold moves with the channel's calibration
	int16_t sq = rf_squelch(&cal, hz, 1);
	at1846s_modify(&rf, 0, 0x3F, 0x00FFu, sq == 0 ? 0x2800u : (uint16_t)((uint16_t)sq << 8));
	spk_lines();		// the route, if the core has the speaker open
	at1846s_set_state(&rf, AT1846S_STATE_RX);
	mode_now = RADIO_MODE_FM;
#if CONFIG_DMR
	// The baseband's analog voice path, and its low-pass following the channel's width
	d878uvii_modem_analog(bw != RADIO_BW_12K5);
#endif
	return true;
}

static bool tx(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tone)
{
	if (!((hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 480000000u))) {
		return false;
	}
	uint16_t drive = drive_override != 0 ? drive_override : rf_power_dac(&cal, hz, power);
	if (drive == 0) {
		return false;		// no calibration for this frequency and level: no transmission
	}
	mode_now = mode_now == RADIO_MODE_FM ? RADIO_MODE_FM : RADIO_MODE_DMR;
	tx_hz = hz;
	tx_drive_word = drive;
	power_level = power;
	at1846s_set_state(&rf, AT1846S_STATE_IDLE);
	at1846s_set_bandwidth(&rf, bw == RADIO_BW_12K5 ? AT1846S_BW_12K5 : AT1846S_BW_25K);
	band_select(hz);

	if (mode_now == RADIO_MODE_FM) {
		at1846s_set_mode(&rf, AT1846S_MODE_FM);
		at1846s_set_freq(&rf, hz, hz);
		RF_TABLE(tx_table);
		at1846s_set_tx_tone(&rf, tone != NULL ? chip_tone(tone->type) : AT1846S_TONE_NONE,
				    tone != NULL ? tone->value : 0);
		spk_lines();	// the route, if the core has the speaker open
		at1846s_set_state(&rf, AT1846S_STATE_FM_TX);
		keyed = true;
		tx_fm = true;
		gates_key(drive);
		return true;
	}
	// DMR: the baseband modulates the chip's audio input, and the PA follows the baseband's slot line burst by burst
	at1846s_set_mode(&rf, AT1846S_MODE_DMR);
	at1846s_set_freq(&rf, hz, hz);
	at1846s_set_state(&rf, AT1846S_STATE_DMR_TX);
	if (!pa_gate_can_key(mcu_pin_read(PIN_DMR_TX_BURST))) {
		burst_refused++;
		at1846s_set_state(&rf, AT1846S_STATE_IDLE);
		return false;
	}
	keyed = true;
	tx_fm = false;
	burst_arm(drive);
	return true;
}

static void tx_off(void)
{
	if (!keyed) {
		gates_off();
		return;
	}
	keyed = false;
	if (tx_fm) {
		gates_unkey();
	} else {
		burst_disarm();
	}
	drive_override = 0;
	at1846s_set_state(&rf, AT1846S_STATE_IDLE);
	at1846s_set_mode(&rf, AT1846S_MODE_FM);
	// A key-up refused before the first tune leaves rx_hz at 0: retuning to it would write the synthesizer and the
	// tone registers for a channel that was never set
	if (rx_hz != 0u) {
		at1846s_set_freq(&rf, rx_hz, rx_hz);
		rx_tune(rx_hz);
		apply_tone();
	}
	at1846s_set_state(&rf, AT1846S_STATE_RX);
	mode_now = RADIO_MODE_FM;
}

static void status(radio_status_t *st)
{
	uint8_t rssi = 0, noise = 0;
	uint16_t flags = 0;

	at1846s_read_signal(&rf, &rssi, &noise);
	at1846s_read_flags(&rf, &flags);
	st->rssi_dbm = (int16_t)((int16_t)rssi / 2 - 120);	// the chip's 1 dB scale, from the vendor's dBm curve
	st->noise = noise;
	st->carrier = (flags & AT1846S_FLAG_SQ) != 0;
	st->tone_ok = at1846s_tone_match(flags, chip_tone(rx_tone_set ? rx_tone.type : TONE_NONE));
}

void d878uvii_rx_raw(uint16_t *rssi, uint16_t *noise, bool *signal)
{
	uint8_t r = 0, n = 0;
	uint16_t flags = 0;

	at1846s_read_signal(&rf, &r, &n);
	at1846s_read_flags(&rf, &flags);
	*rssi = r;
	*noise = n;
	*signal = (flags & AT1846S_FLAG_SQ) != 0;
}

static void audio(bool on)
{
	audio_on = on;
	spk_lines();
}

static void speaker_mute(bool mute)
{
	(void)mute;	// the amplifier follows the three sources in spk_lines(); a board mute would drop the tuner too
	spk_lines();
}

// The beeper: its tone enters the baseband's audio input (PB9) and reaches the amplifier through the codec, like received
// audio, so the route comes up for it. The amplifier's enable is already up (spk_lines keeps it so while the radio is on)
void d878uvii_beep_amp(bool on)
{
	beep_on = on;
	spk_lines();
}

static void volume(uint8_t percent)
{
	// The vendor clears the amplifier's enable at volume 0 and only then; that is a real mute of its own, not a mute
	// of the codec (which has one), so the board follows it
	amp_on = percent != 0;
	spk_lines();
	d878uvii_radio_volume(percent);
}

static void mic_gain(int8_t db)
{
	mic_gain_db = db;		// applied at the next transmission's start
}

static void rx_sleep(bool sleep)
{
	if (sleep) {
		at1846s_set_state(&rf, AT1846S_STATE_OFF);
	} else {
		at1846s_set_state(&rf, AT1846S_STATE_RX);
	}
}

static uint16_t tx_drive_level(uint32_t hz, uint8_t level)
{
	return rf_power_dac(&cal, hz, level);
}

static bool tx_drive(uint16_t drive)
{
	if (drive > 0x0FFFu) {
		return false;
	}
	drive_override = drive;
	return true;
}

static bool tx_drive_now(uint16_t drive)
{
	if (!keyed || !tx_fm || drive > 0x0FFFu) {
		return false;
	}
	mcu_dac_write(0, drive);
	return true;
}

static uint16_t tx_drive_top(void)
{
	return keyed && tx_fm ? rf_power_dac(&cal, tx_hz, RF_LEVELS - 1u) : 0;
}

// What the modem's per-transmission set-up needs: the frequency it is keyed on picks the band's modulator gain, and the
// level decides whether the slot timing is the calibrated one or its low-power twin
uint32_t d878uvii_tx_hz(void)
{
	return tx_hz;
}

uint8_t d878uvii_tx_power(void)
{
	return power_level;
}

#if CONFIG_FM_TX_TONES
// The FM transmitter's tones (the 1750 Hz burst, the roger beep, a signalling chain's tones, a Morse ID): the MCU's tone
// generator on PB9, into the baseband's audio input, which is the path DTMF and APRS's AFSK already use. The chip's
// 0x57 and 0x59 are the transmission's deviation words, set by the TX table at key-up and left alone here
static bool tx_tone(uint16_t hz)
{
	if (!keyed || !tx_fm) {
		return false;
	}
	return d878uvii_tx_tone(hz);
}

static bool tx_tone_key(bool down)
{
	return keyed && tx_fm && d878uvii_tx_tone_key(down);
}
#endif

// The DCS turn-off tail: the chip's own 134.4 Hz tone before the carrier drops (hal_radio_t.tx_tail)
#if CONFIG_SUBTONE
static bool tx_tail(bool on)
{
	return keyed && tx_fm && at1846s_tx_tail(&rf, on);
}
#endif

#if CONFIG_DTMF
// DTMF on PB9 while keyed on FM: a new digit only changes the pair, 0 stops it
static bool tx_dtmf(char digit)
{
	if (!keyed || !tx_fm) {
		return false;
	}
	if (digit == 0) {
		d878uvii_tone_stop();
		return true;
	}
	uint16_t lo, hi;
	if (!dtmf_pair(digit, &lo, &hi)) {
		return false;
	}
	d878uvii_dtmf_start(lo, hi);
	return true;
}
#endif

bool d878uvii_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	// The driver owns register 0x7F (the page latch) and keeps a cache per page, so a write that reached either would
	// corrupt the page the cache believes it is on; and the cache would swallow a plain write it already holds, so a
	// debug write goes out forced
	if (chip != 0 || page > 1u || reg >= 0x7Fu) {
		return false;
	}
	if (write) {
		if (!at1846s_write_force(&rf, page, reg, (uint16_t)*val)) {
			return false;
		}
	}
	uint16_t v = 0;
	if (!at1846s_read(&rf, page, reg, &v)) {
		return false;
	}
	*val = v;
	return true;
}

int d878uvii_chip_reg_bytes(uint8_t chip, uint8_t page, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			    uint8_t cap)
{
	(void)data;
	(void)n;
	(void)out;
	(void)cap;
	if (chip == 0 && n == 0 && cap >= 2u) {
		uint16_t v = 0;
		if (!at1846s_read(&rf, page, reg, &v)) {
			return -1;
		}
		out[0] = (uint8_t)(v >> 8);
		out[1] = (uint8_t)v;
		return 2;
	}
	return -1;
}

// The tone path's input select: a deliberate no-op. The AT1846S has one modulator input and it is the baseband's codec
// output at all times (docs/spec/hardware-d878uvii.md 8); PB9, which carries DTMF, the FM tones and AFSK, reaches it
// through the baseband's own analog input, so a keyed FM transmission is already set up for the tones and there is no
// register that selects them. The answer is therefore only whether a transmission can take them now. Should an on-air
// check find the tones silent while the FM voice path works, the RF chip's GPIO3 (register 0x1F bits 7:6) is the one
// field the vendor moves at transmit start and this board never writes; that is the thing to try, with a receiver
bool d878uvii_line_in(bool on)
{
	(void)on;
	return keyed && tx_fm;
}

// The Bluetooth module's supply may only change while no audio path is live (bt_d878uvii.c asks): the module shares the
// microphone and speaker lines, so not while the radio is on air
bool d878uvii_bt_quiet(void)
{
	return !keyed;
}

// The GPS module's supply is the AT1846S's GPIO2: the chip's GPIO register (0x1F) holds two bits per pin, 11 for high
// and 10 for low, so the module is off until these bits are set. Nothing else writes them after the start-up table
void d878uvii_gps_power(bool on)
{
	at1846s_modify(&rf, 0, 0x1F, (uint16_t)~0x0030u, on ? 0x0030u : 0x0020u);
}

const hal_radio_t d878uvii_radio = {
	.init = init,
	.set_mode = set_mode,
	.rx = rx,
	.tx = tx,
	.tx_off = tx_off,
	.status = status,
	.audio = audio,
	.speaker_mute = speaker_mute,
	.volume = volume,
	.volume_pcm = false,
#if CONFIG_FM_TX_TONES
	.tx_tone = tx_tone,
	.tx_tone_key = tx_tone_key,
#endif
#if CONFIG_SUBTONE
	.tx_tail = tx_tail,
#endif
#if CONFIG_DTMF
	.tx_dtmf = tx_dtmf,
#endif
	.rx_sleep = rx_sleep,
	.mic_gain = mic_gain,
#if CONFIG_BEEP
	// The beeper on PB9 (tone_d878uvii.c): BOARD_NO_PCM leaves every beep to the board
	.beep_tone = d878uvii_tone_beep,
	.beep_lead_ms = 0,
#endif
	.tx_drive_level = tx_drive_level,
	.tx_drive = tx_drive,
	.tx_drive_now = tx_drive_now,
	.tx_drive_top = tx_drive_top,
};
