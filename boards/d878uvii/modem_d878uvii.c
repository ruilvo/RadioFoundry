// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus DMR baseband: the SCT3258 on its 8-bit host port, bit-banged on GPIO, and the SCT driver
// (drivers/modem/sct) on top. The boot block comes from the codec slot the flashing tool fills from the user's own stock
// file; without it the radio runs FM only.
#include <stddef.h>
#include <string.h>
#include "d878uvii.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "modem/sct/sct_host.h"
#include "modem/sct/sct_dmr.h"
#include "rf_plan.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#endif
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#if CONFIG_DMR

// With P25 or NXDN the task also runs the air tap's poll, and the framer and the mode's receive hooks under it: an
// NXDN call's start looks its scrambler key up in the codeplug, down to a NAND read's lock, 1568 bytes at worst (make
// stack-check, the AT32 build). With the overhead and margin, 478 words, 8 bytes to spare
#if CONFIG_AIR
#define MODEM_TASK_STACK	478
#else
#define MODEM_TASK_STACK	288
#endif
#define MODEM_TASK_PRIORITY	(configMAX_PRIORITIES - 2)
#define MODEM_POLL_MS		2
// The chip answers about 2.15 s after the boot block (measured at HOBIB on a radio): 2 s gave up just before it
#define BOOT_TIMEOUT_MS		5000
#define BOOT_POLL_MS		10
// CRC-32 (zlib) of the 2048-byte boot block every stock image holds (SHA-256 743515b9...): the slot holds it, not an
// erased page or something else
#define BOOT_BLOCK_CRC32	0x024F600Au

extern const uint8_t __codec_slot[];

// The voice set-up, sent after the boot. The codec is a TLV320AIC3204, the vocoder AMBE+2
#define VOICE_CODEC		1
#define VOICE_VOCODER		4
// The codec's levels and the voice gains when the calibration says nothing: four levels (line out left and right, the
// right input, the headphone driver), then the digital mode speaker and microphone gains (MSB first). The calibration's
// own copy sits in its baseband block (rf_plan.h) and is read from there in cal_values
static const uint8_t cal_audio_default[11] = {
	0x08, 0x04, 0x14, 0x14, 0x00, 0x00, 0x00, 0x05, 0x46, 0x07, 0xD0,
};
#define CAL_SPK		7	// the speaker gain's two bytes, from the array's start
#define CAL_MIC		9	// the microphone gain's two bytes
// The slot timing when the calibration has not written its own: the low power level's, where an output that switches
// instead of ramping moves the slot line (rf_plan.h's shift is already in the first two bytes)
static const uint8_t cal_offset_default[8] = { 0x00, 0x82, 0x02, 0xD0, 0x02, 0xD0, 0x02, 0xD0 };
// The middle of five microphone gain steps
#define MIC_GAIN		0x20

static volatile bool boot_done;		// the boot has ended, either way (modem_task)
static volatile bool booted;	// false again while a restart boots the chip (modem_task)
static sct_boot_result_t boot_result = SCT_BOOT_SILENT;
static SemaphoreHandle_t lock;
static sct_rx_t rx;

// The bus has no wait line: about 1 us inside each strobe. Strobes of about 30 ns got no answer on a radio
#define STROBE_US		1u
#define RESET_RUN_MS		100u	// after RSTN goes high, before the boot block
#define SUPPLY_OFF_MS		300u	// supply and lines held low before the power-up
static inline void settle(void)
{
	hal_delay_us(STROBE_US);
}

// PD8-PD15: outputs only while a write runs; between writes inputs with pull-up
static void data_dir(bool out)
{
	if (out) {
		mcu_port_high_byte_dir(HPI_DATA_PORT, true);
	} else {
		mcu_port_high_byte_pullup(HPI_DATA_PORT);
	}
}

// A write: CS low once for the whole transfer; per byte WR low, then the data, then WR high
// (the chip latches on WR's rise, inferred). No handshake: the boot block's 2048 bytes go out back to back
static bool hpi_write(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	data_dir(true);
	mcu_pin_write(PIN_HPI_CS, false);
	for (uint16_t i = 0; i < len; i++) {
		uint8_t v = buf[i];

		mcu_pin_write(PIN_HPI_WR, false);
		settle();
		mcu_port_put(HPI_DATA_PORT, (uint16_t)(v << HPI_DATA_SHIFT), (uint16_t)((uint8_t)~v << HPI_DATA_SHIFT));
		settle();
		mcu_pin_write(PIN_HPI_WR, true);
		settle();
	}
	mcu_pin_write(PIN_HPI_CS, true);
	data_dir(false);
	return true;
}

static uint8_t read_byte(void)
{
	mcu_pin_write(PIN_HPI_CS, false);
	mcu_pin_write(PIN_HPI_RD, false);
	settle();
	uint8_t v = (uint8_t)(mcu_port_read(HPI_DATA_PORT) >> HPI_DATA_SHIFT);

	mcu_pin_write(PIN_HPI_RD, true);
	mcu_pin_write(PIN_HPI_CS, true);
	settle();
	return v;
}

// HOBIB low: the chip has a word waiting. Whole words only (16-bit mode)
static uint16_t hpi_read(uint8_t *buf, uint16_t max, void *ctx)
{
	(void)ctx;
	uint16_t n = 0;

	while (n + 2 <= max && !mcu_pin_read(PIN_HPI_HOBI)) {
		buf[n++] = read_byte();
		buf[n++] = read_byte();
	}
	return n;
}

// The power-up: supply on, strobes idle high, PIO1 driven low (the Intel bus strap), RSTN high 100 ms, low 500 ms (the
// reset), then high again: the chip runs and latches PIO1 (measured on a radio: left low, it never answered)
static void hpi_reset(void *ctx)
{
	(void)ctx;
	// Off first: supply low and every line low, so the chip powers up from cold even after a warm reset of the MCU
	// (the GPIO reset state floats the supply enable and may leave it on)
	mcu_pin_out(PIN_SCT_ENABLE, false, false);
	mcu_pin_out(PIN_HPI_CS, false, false);
	mcu_pin_out(PIN_HPI_WR, false, false);
	mcu_pin_out(PIN_HPI_RD, false, false);
	mcu_pin_out(PIN_HPI_RESET, false, false);
	mcu_pin_out(PIN_BB_WAKE, false, false);
	mcu_pin_out(PIN_BB_RESTART, false, false);
	mcu_pin_out(PIN_SCT_PIO1, false, false);
	mcu_pin_out(PIN_BB_SLEEP, false, false);
	mcu_pin_out(PIN_SCT_PC6, false, false);
	data_dir(true);
	mcu_port_put(HPI_DATA_PORT, 0, (uint16_t)(0xFFu << HPI_DATA_SHIFT));
	hal_delay_ms(SUPPLY_OFF_MS);
	data_dir(false);
	mcu_pin_out(PIN_SCT_ENABLE, true, false);
	mcu_pin_out(PIN_HPI_CS, true, false);
	mcu_pin_out(PIN_HPI_WR, true, false);
	mcu_pin_out(PIN_HPI_RD, true, false);
	mcu_pin_out(PIN_BB_WAKE, false, false);
	mcu_pin_out(PIN_BB_RESTART, false, false);
	mcu_pin_out(PIN_SCT_PIO1, false, false);	// the strap: driven low through RSTN's rise selects the Intel bus
	mcu_pin_out(PIN_BB_SLEEP, false, false);
	mcu_pin_out(PIN_SCT_PC6, true, false);
	mcu_pin_in(PIN_HPI_HOBI, MCU_PULL_UP);	// an undriven line reads idle, not "a word waiting"
	data_dir(false);
	hal_delay_ms(100);
	mcu_pin_out(PIN_HPI_RESET, true, false);
	hal_delay_ms(100);
	mcu_pin_write(PIN_HPI_RESET, false);
	hal_delay_ms(500);
	mcu_pin_write(PIN_HPI_RESET, true);
	// The chip has latched PIO1: released to the pull-down after the rise; a pull-down alone loses to the chip's
	// side and the strap read Motorola (measured on a radio: no answer)
	mcu_pin_in(PIN_SCT_PIO1, MCU_PULL_DOWN);
	// The chip's ROM gets time to start before the boot block
	hal_delay_ms(RESET_RUN_MS);
}

static uint32_t crc32(const uint8_t *p, uint32_t len)
{
	uint32_t crc = 0xFFFFFFFFu;

	while (len-- != 0) {
		crc ^= *p++;
		for (int b = 0; b < 8; b++)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return ~crc;
}

#define CODEC_HPL		0	// the headphone driver's write in codec_writes
#define CODEC_OUTPUTS		3	// the first writes: the outputs, which rec_mute mutes in the same order

// The levels from calibration first, the outputs leading. The calibration block holds them as LOL, LOR, the right
// MICPGA, HPL (cal_at)
static sct_codec_write_t codec_writes[] = {
	{ 1, 0x10, 0 },			// HPL (CODEC_HPL)
	{ 1, 0x12, 0 },			// LOL
	{ 1, 0x13, 0 },			// LOR
	{ 1, 0x3C, 0 },
	{ 1, 0x34, 0x80 },
	{ 0, 0x56, 0x80 | MIC_GAIN },
	{ 0, 0x58, MIC_GAIN },
};

// The digital mode speaker and microphone gains (MSB first), from the calibration's baseband block
static uint8_t spk_gain[2];
static uint8_t mic_gain[2];

// The modulator's gain word for each band, UHF first then VHF, from the calibration's baseband blocks: it is what sets
// the deviation the baseband drives the transmitter's modulator with. 0x0800 is Q16.11's 0 dB, the chip's own default,
// which is what goes out when there is no calibration to read
static uint8_t mod_gain[2][2] = { { 0x08, 0x00 }, { 0x08, 0x00 } };
// The burst's slot timing, from the calibration, and what goes out for this transmission after the level's shift
static uint8_t slot_timing[8];
static uint8_t dmr_offset[8];

// MODOUT_CONFIG: byte 0 the delay of LOR against LOL in 10.4 us steps, signed; bytes 1-4 fixed. The 4FSK is on LOL,
// and LOL later by 21 steps (0xEB) puts the burst on the repeater's grid with the DAC filter of codec_start. The value
// was measured on another radio of this family, which keeps the same baseband
static const uint8_t modout_config[5] = { 0xEB, 0x10, 0x00, 0x00, 0x00 };

static sct_field_t tx_fields[] = {
	{ SCT_F_MOD_GAIN, sizeof(mod_gain[0]), mod_gain[0] },
	{ SCT_F_DMR_OFFSET, sizeof(dmr_offset), dmr_offset },
	{ SCT_F_MODOUT_CONFIG, sizeof(modout_config), modout_config },
};

static uint8_t port_tx_fields(const sct_field_t **fields, void *ctx)
{
	(void)ctx;
	// The core keys the RF chips before the modem's transmission begins, so the frequency and the level here are this
	// transmission's: the modulator gain follows the band, and the slot timing follows the level, because an output
	// that switches instead of ramping moves the slot line
	uint32_t hz = d878uvii_tx_hz();
	bool uhf = rf_bb_block(hz) == RF_BB_UHF;
	tx_fields[0].data = mod_gain[uhf ? 0 : 1];
	memcpy(dmr_offset, slot_timing, sizeof(dmr_offset));
	if (d878uvii_tx_power() < 2u) {
		dmr_offset[1] = (uint8_t)(slot_timing[1] + RF_SLOT_LOW_POWER_SHIFT);
	}
	*fields = tx_fields;
	return sizeof(tx_fields) / sizeof(tx_fields[0]);
}

static const sct_field_t voice_fields[] = {
	{ SCT_F_DIGI_SPK_GAIN, sizeof(spk_gain), spk_gain },
	{ SCT_F_DIGI_MIC_GAIN, sizeof(mic_gain), mic_gain },
};

static const sct_voice_t voice = {
	.codec = VOICE_CODEC,
	.vocoder = VOICE_VOCODER,
	.fields = voice_fields,
	.field_count = sizeof(voice_fields) / sizeof(voice_fields[0]),
	.codec_writes = codec_writes,
	.codec_count = sizeof(codec_writes) / sizeof(codec_writes[0]),
};

// The rest of the DMR start but MODOUT_CONFIG and DMR_OFFSET (in tx_fields, which also rewrites the slot timing per
// transmission): the squelch's fixed levels (no gain adjustment, LNA 2, AGC, OOBE every 80 ms, carrier thresholds
// 0x1770 / 0x157C for digital and analog) and the demodulator's auto calibration
static const uint8_t sq_level[12] = { 0x00, 0x02, 0x00, 0x3C, 0x17, 0x70, 0x15, 0x7C, 0x17, 0x70, 0x15, 0x7C };
static const uint8_t demod_gain[2] = { 0x00, 0x00 };

static const sct_field_t start_fields[] = {
	{ SCT_F_DMR_OFFSET, sizeof(dmr_offset), dmr_offset },
	{ SCT_F_SQ_LEVEL, sizeof(sq_level), sq_level },
	{ SCT_F_DEMOD_GAIN, sizeof(demod_gain), demod_gain },
};

// The codec's DAC on processing block PRB_P17 (page 0 register 60): interpolation filter C, 13 samples of delay where
// the baseband's own set-up has 18, so 0.41 ms less on the 4FSK's way out. It takes effect
// with the DAC running
static const sct_codec_write_t codec_start[] = { { 0, 0x3C, 17 } };

// The headphone driver muted while transmitting; codec_writes[CODEC_HPL] restores it
static const sct_codec_write_t hpl_mute = { 1, 0x10, 0x40 };

// The ADC muted once the call is ending, left and right (TLV320AIC3204 page 0 register 82, bits 7 and 3)
static const sct_codec_write_t mic_off = { 0, 0x52, 0x88 };
static const sct_codec_write_t mic_on = { 0, 0x52, 0x00 };
// The codec's outputs muted while the encoder runs for a P25 or NXDN transmission: its loop-back plays the encoded
// microphone on them, and with the headphone and line drivers on, that audio went out on top of PB9's samples (off air,
// about 2 dB more FM audio, most below 2 kHz). The first CODEC_OUTPUTS of codec_writes restore them
static const sct_codec_write_t rec_mute[CODEC_OUTPUTS] = { { 1, 0x10, 0x40 }, { 1, 0x12, 0x40 }, { 1, 0x13, 0x40 } };

// The calibration copy in use: its marks say which one was written last. The NAND is up before the modem is set up, so
// the trims are read here rather than after the radio's own load
static bool cal_current(uint32_t base)
{
	uint8_t m[8];

	if (!d878uvii_nand_read_any(base + RF_CAL_MARKS, m, sizeof(m), NULL))
		return false;
	bool superseded = m[0] == 0xAA && m[1] == 0xAA && m[2] == 0x55 && m[3] == 0x55;
	bool written = m[4] == 0x55 && m[5] == 0x55 && m[6] == 0xAA && m[7] == 0xAA;

	return written && !superseded;
}

// The copy's address, 0 when the NAND isn't up or holds neither
static uint32_t cal_base(void)
{
	if (!d878uvii_nand_ready())
		return 0;
	if (cal_current(RF_CAL_COPY_A))
		return RF_CAL_COPY_A;
	return cal_current(RF_CAL_COPY_B) ? RF_CAL_COPY_B : 0;
}

// The codec's levels, the digital mode gains, the modulator's gain per band and the slot timing, from the calibration.
// Whatever it does not have keeps the nominal value above
static void cal_values(void)
{
	static const uint8_t cal_at[4] = { 1, 2, 3, 0 };	// codec_writes' index of each level
	static uint8_t bb[2][39];
	uint8_t mark = 0;
	uint32_t base = cal_base();

	for (int i = 0; i < 4; i++)
		codec_writes[cal_at[i]].value = cal_audio_default[i];
	memcpy(spk_gain, &cal_audio_default[CAL_SPK], sizeof(spk_gain));
	memcpy(mic_gain, &cal_audio_default[CAL_MIC], sizeof(mic_gain));
	memcpy(slot_timing, cal_offset_default, sizeof(slot_timing));
	memcpy(dmr_offset, slot_timing, sizeof(dmr_offset));

	if (base == 0)
		return;
	// The per-band blocks, UHF then VHF; the modulator gain is in each, the voice gains in the UHF one for both bands
	if (d878uvii_nand_read_any(base + RF_BB_UHF, bb[0], sizeof(bb[0]), NULL) &&
	    d878uvii_nand_read_any(base + RF_BB_VHF, bb[1], sizeof(bb[1]), NULL)) {
		for (int band = 0; band < 2; band++) {
			uint16_t g = (uint16_t)(bb[band][RF_BB_MOD_GAIN] << 8 | bb[band][RF_BB_MOD_GAIN + 1]);
			// An erased or absurd gain would be driven straight into the modulator, where too much is splatter and
			// too little is a signal nobody hears: a quarter to eight times 0 dB only
			if (g >= 0x0200u && g <= 0x4000u) {
				memcpy(mod_gain[band], &bb[band][RF_BB_MOD_GAIN], sizeof(mod_gain[band]));
			}
		}
		if (bb[0][RF_BB_DIGI_SPK] != 0xFF || bb[0][RF_BB_DIGI_SPK + 1] != 0xFF)
			memcpy(spk_gain, &bb[0][RF_BB_DIGI_SPK], sizeof(spk_gain));
		if (bb[0][RF_BB_DIGI_MIC] != 0xFF || bb[0][RF_BB_DIGI_MIC + 1] != 0xFF)
			memcpy(mic_gain, &bb[0][RF_BB_DIGI_MIC], sizeof(mic_gain));
	}
	// The slot timing is the calibrated one only when its marker says the calibration wrote it
	if (d878uvii_nand_read_any(base + RF_SLOT_TIMING, slot_timing, sizeof(slot_timing), NULL) &&
	    d878uvii_nand_read_any(base + RF_SLOT_MARK, &mark, sizeof(mark), NULL) && mark == RF_SLOT_WRITTEN) {
		memcpy(dmr_offset, slot_timing, sizeof(dmr_offset));
	}
}

static const sct_host_t host = {
	.write = hpi_write,
	.read = hpi_read,
	.reset = hpi_reset,
	.delay_ms = hal_delay_ms,
	.now_ms = hal_millis,
	.boot = SCT_BOOT_BLOCK,
	.boot_block = __codec_slot,
	.voice = &voice,
};

#define FIELD_WAIT_MS	200	// the manual's 40 ms for most fields, with room for a busy modem task
#define IDENT_RETRY_MS	1000	// an identity query unanswered: asked again this much later, IDENT_TRIES times in a pass
#define IDENT_GAP_MS	50	// between queries, so a CHIP_REG waiting for the slot gets it
#define IDENT_AGAIN_MS	30000	// a pass left some unanswered: another pass for those this much later
#define FIELD_TAKE_MS	(2 * FIELD_WAIT_MS + 50)	// CHIP_REG's wait for the slot: longer than an identity query holds it

// The engine has one field slot, so its users take turns: the debug link's CHIP_REG (d878uvii_modem_field_bytes) and
// the identity queries below
static SemaphoreHandle_t field_mutex;

// The baseband's answers to the Packet Interface's identity queries (Q_PRO_STR, Q_HW_VER, Q_SW_VER, Q_CID_SN),
// in a TYPE 3 packet, asked by the modem task without waiting on the answer: one query at a
// time, a poll looks for its answer. Asked only once d878uvii_modem_identity has been called (the diagnostics page), so
// the engine's field slot stays idle in normal use, and only while the engine has nothing of its own out
// (sct_dmr_field_begin refuses then). One left unanswered IDENT_TRIES times waits for the next pass.
// d878uvii_modem_identity reads them
#define IDENT_TRIES	3
static const uint8_t ident_id[D878UVII_SCT_IDENTITY] = {
	[D878UVII_SCT_PRO] = 0x30, [D878UVII_SCT_HW] = 0x31, [D878UVII_SCT_SW] = 0x32, [D878UVII_SCT_CID] = 0x33,
};
static struct {
	uint8_t d[D878UVII_SCT_IDENTITY][SCT_DMR_FIELD_MAX];
	volatile int8_t n[D878UVII_SCT_IDENTITY];	// bytes answered; -1 not yet
	volatile bool wanted;	// d878uvii_modem_identity was called
	uint8_t q;		// the query asked now or next
	uint8_t tries;		// ... its answers missed
	bool asked;		// ... it is out, since at
	uint32_t at;
	uint32_t next_ms;	// none goes before this
} ident = { .n = { -1, -1, -1, -1 } };

static void ident_step(uint32_t now)
{
	if (!ident.wanted || field_mutex == NULL)
		return;
	if (!ident.asked) {
		while (ident.q < D878UVII_SCT_IDENTITY && ident.n[ident.q] >= 0)
			ident.q++;	// answered in an earlier pass
		if (ident.q >= D878UVII_SCT_IDENTITY) {
			uint8_t q = 0;
			while (q < D878UVII_SCT_IDENTITY && ident.n[q] >= 0)
				q++;
			if (q >= D878UVII_SCT_IDENTITY || (int32_t)(now - ident.next_ms) < 0)
				return;	// all answered, or the next pass not due
			ident.q = q;
		}
		if ((int32_t)(now - ident.next_ms) < 0 || xSemaphoreTake(field_mutex, 0) != pdTRUE)
			return;
		if (!sct_dmr_field_begin(0x03, ident_id[ident.q], NULL, 0, true)) {
			xSemaphoreGive(field_mutex);	// the engine not running (FM) or busy: later, not counted
			ident.next_ms = now + IDENT_RETRY_MS;
			return;
		}
		ident.asked = true;
		ident.at = now;
		return;
	}
	uint8_t got = 0;
	int r = sct_dmr_field_poll(ident.d[ident.q], SCT_DMR_FIELD_MAX, &got);

	if (r == 0 && (int32_t)(now - ident.at) < FIELD_WAIT_MS)
		return;
	if (r == 0)
		sct_dmr_field_cancel();
	xSemaphoreGive(field_mutex);
	ident.asked = false;
	if (r > 0) {
		ident.n[ident.q] = (int8_t)got;
	} else if (++ident.tries < IDENT_TRIES) {
		ident.next_ms = now + IDENT_RETRY_MS;
		return;
	}
	ident.q++;
	ident.tries = 0;
	ident.next_ms = now + (ident.q < D878UVII_SCT_IDENTITY ? IDENT_GAP_MS : IDENT_AGAIN_MS);
}

int d878uvii_modem_identity(uint8_t q, const uint8_t **d)
{
	ident.wanted = true;
	if (q >= D878UVII_SCT_IDENTITY || ident.n[q] < 0)
		return -1;
	*d = ident.d[q];
	return ident.n[q];
}

static bool port_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	(void)ctx;
	if (!booted)
		return false;	// the chip restarts (modem_task): its bus belongs to the boot
	return sct_host_send(&host, buf, len);
}

static bool port_ready(void *ctx)
{
	(void)ctx;
	// The boot takes seconds and runs in modem_task, so the screen comes up first: the DMR start waits for its result
	while (!boot_done)
		vTaskDelay(pdMS_TO_TICKS(BOOT_POLL_MS));
	return booted;
}

static void port_lock(void *ctx)
{
	(void)ctx;
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
		xSemaphoreTakeRecursive(lock, portMAX_DELAY);
}

static void port_unlock(void *ctx)
{
	(void)ctx;
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
		xSemaphoreGiveRecursive(lock);
}

// DMR_CALL_OPTION and REPORT_FIELD. Byte 0: the chip's own squelch off (bit 6 clear), so the
// board's carrier (d878uvii_modem_carrier) and the return to receive below start the sync search; with it on, a lone
// burst soon after a transmission went undecoded. No RF control (the MCU keys the RF chips). Byte 2: four good CACH,
// two LC header repeats. Byte 3: every idle frame, CSBK, LC header and terminator reported. The stack takes a repeater
// as up for 300 ms after its last burst, so with idle frames reported once a repeater's idle outbound never showed as
// up. A byte 3 of 0x44 reports identical LC headers and terminators once, and whether the chip forgets them between
// calls is not known: a second call with the same LC could go unreported. The stack takes repeats as from a burst
// modem. Bit 6 of bytes 1 and 3 and byte 4 are reserved in the Packet Interface document.
// CARRIER_READY 2 (CR_READY below) 14 ms after each transmission. With the burst line's edges the transmission ends
// about 2 ms after the last burst's fall and the receiver is set up about 8 ms after it, so CARRIER_READY goes out
// about 16 ms after the fall. A one-burst reply 62.5 ms after our last burst then decodes; one 32.5 ms after it does
// not
#define CR_READY	2
static const sct_dmr_port_t port = {
	.send = port_send,
	.call_option = { 0x01, 0x40, 0x42, 0x4F, 0x08 },
	.report_field = 0xFF,
	.rx_ready = CR_READY,
	.rx_settle_ms = 14,
	.burst_edges = d878uvii_burst_edges,
	.start_fields = start_fields,
	.start_count = sizeof(start_fields) / sizeof(start_fields[0]),
	.codec_tx = &hpl_mute,
	.codec_rx = &codec_writes[CODEC_HPL],
	.codec_mic_off = &mic_off,
	.codec_mic_on = &mic_on,
	.codec_rec = rec_mute,
	.codec_rec_end = codec_writes,
	.codec_rec_count = CODEC_OUTPUTS,
	.codec_start = codec_start,
	.codec_start_count = sizeof(codec_start) / sizeof(codec_start[0]),
	.tx_fields = port_tx_fields,
	.ready = port_ready,
	.lock = port_lock,
	.unlock = port_unlock,
};

static void on_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	(void)ctx;
	sct_dmr_packet(pkt, len, hal_millis());
}

#if CONFIG_AIR
void d878uvii_modem_lock(void)
{
	port_lock(NULL);
}

void d878uvii_modem_unlock(void)
{
	port_unlock(NULL);
}
#endif

// Without the boot block the task runs only for the air tap (P25 and NXDN receive need no baseband)
static void modem_task(void *arg)
{
	bool block = arg != NULL;

	if (block) {
		// The boot block's load is a tight bus loop for seconds: at this task's priority it would starve the
		// start-up task, the screen and the debug link, as on the restarts below
		vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 1);
		boot_result = sct_host_boot(&host, &rx, BOOT_TIMEOUT_MS);
		vTaskPrioritySet(NULL, MODEM_TASK_PRIORITY);
		booted = boot_result == SCT_BOOT_OK;
		boot_done = true;
		if (!booted)
			sct_dmr_restarted(false, hal_millis());	// a fault of its own: restarted like a chip that went silent
	}
	while (!block && !CONFIG_AIR)
		vTaskDelay(portMAX_DELAY);	// FM only: nothing to poll
	for (;;) {
		// A chip that stopped answering, or whose boot failed, is reset and booted again (docs/spec/modem-sct.md 11).
		// Asked on every pass, booted or not, so a failed restart gets the next one. The engine's lock isn't held:
		// the boot takes seconds, and a call to the engine meanwhile finds booted false
		if (block && sct_dmr_restart_due(hal_millis())) {
			// Cleared under the lock the engine sends under, so no send is halfway when the boot takes the bus. Only
			// this task reads the bus, so no other task can take the boot's answers
			port_lock(NULL);
			booted = false;
			port_unlock(NULL);
			// The boot block's load is a tight bus loop for seconds: at this task's priority it would starve the
			// radio task, the screen and the debug link
			vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 1);
			boot_result = sct_host_boot(&host, &rx, BOOT_TIMEOUT_MS);
			vTaskPrioritySet(NULL, MODEM_TASK_PRIORITY);
			booted = boot_result == SCT_BOOT_OK;
			sct_dmr_restarted(booted, hal_millis());
			d878uvii_modem_voice_path_reset();
		}
		if (booted) {
			port_lock(NULL);
			sct_host_poll(&host, &rx, on_packet, NULL);
			port_unlock(NULL);
			sct_dmr_poll(hal_millis());
			ident_step(hal_millis());
		}
#if CONFIG_AIR
		air_tap_poll();		// the samples of an open P25 or NXDN session (rxtap_d878uvii.c)
#endif
		vTaskDelay(pdMS_TO_TICKS(MODEM_POLL_MS));
	}
}

// A baseband field: a write sends data as the field (n bytes: a fixed-length field's length, 0 for a bare command;
// any length for a field with a length byte, such as CHAN_D's voice frames, or an ID the length table doesn't know),
// a query the field's ID alone. Either returns the bytes of the answer copied to out (at most cap and
// SCT_DMR_FIELD_MAX): a query's value, a raw write's answer report (a data memory read), 0 for a write's plain ACK. -1: not booted, a length the field doesn't have, the slot busy, refused or no answer in
// FIELD_WAIT_MS
static int field_io(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool query, uint8_t *out, uint8_t cap)
{
	uint8_t got = 0;
	int res = -1;

	int flen = sct_field_len(id);

	if (!booted || field_mutex == NULL || (!query && flen >= 0 && flen != n))
		return -1;
	if (xSemaphoreTake(field_mutex, pdMS_TO_TICKS(FIELD_TAKE_MS)) != pdTRUE)
		return -1;
	if (sct_dmr_field_begin(type, id, data, n, query)) {
		int t;

		for (t = 0; t < FIELD_WAIT_MS; t += 2) {
			int r = sct_dmr_field_poll(out, cap, &got);

			if (r != 0) {
				res = r < 0 ? -1 : got;
				break;
			}
			vTaskDelay(pdMS_TO_TICKS(2));
		}
		if (t >= FIELD_WAIT_MS)
			sct_dmr_field_cancel();
	}
	xSemaphoreGive(field_mutex);
	return res;
}

// board.chip_reg_bytes's baseband fields: n > 0 writes, n == 0 queries (field_io)
int d878uvii_modem_field_bytes(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, uint8_t *out, uint8_t cap)
{
	return field_io(type, id, data, n, n == 0, out, cap);
}

// board.chip_reg's baseband fields: a field of up to 4 bytes, MSB first
bool d878uvii_modem_field(uint8_t type, uint8_t id, uint32_t *val, bool write)
{
	int len = sct_field_len(id);
	uint8_t d[4];

	if (write) {
		if (len < 0 || len > 4 || (len < 4 && (*val >> (8 * len)) != 0))
			return false;
		for (int i = 0; i < len; i++)
			d[i] = (uint8_t)(*val >> (8 * (len - 1 - i)));
		return field_io(type, id, d, (uint8_t)len, false, NULL, 0) == 0;
	}
	int r = field_io(type, id, NULL, 0, true, d, sizeof(d));
	if (r < 0)
		return false;
	*val = 0;
	for (int i = 0; i < r; i++)
		*val = (*val << 8) | d[i];
	return true;
}

bool d878uvii_modem_init(void)
{
	bool block = crc32(__codec_slot, SCT_BOOT_BLOCK_BYTES) == BOOT_BLOCK_CRC32;

	sct_dmr_init(&port);
	if (!block) {
		boot_result = SCT_BOOT_NO_BLOCK;
		boot_done = true;
		if (!CONFIG_AIR)
			return false;
	} else {
		cal_values();
	}
	lock = xSemaphoreCreateRecursiveMutex();
	field_mutex = xSemaphoreCreateMutex();
	xTaskCreate(modem_task, "modem", MODEM_TASK_STACK, block ? (void *)1 : NULL, MODEM_TASK_PRIORITY, NULL);
	return block;
}

// 2, ready with the phase reversed: with the RF chip's DMR AF output (inverted where the LO is above the signal,
// qa4818.h), that is the polarity the baseband gets on both bands. With 1, no call decodes
void d878uvii_modem_carrier(bool carrier)
{
	if (booted)
		sct_dmr_carrier(carrier ? CR_READY : 0);
}

bool d878uvii_modem_synced(void)
{
	return booted && sct_dmr_synced();
}

// The baseband's voice path, which an FM channel needs and DMR does not: the analog one carries the RF chip's
// demodulated audio to the codec, the digital one shuts it. The chip keeps the choice, so each is sent only when it
// changes, and from the radio task under the link's lock, like any other send. No answer is waited on: the chip applies
// a control field as it arrives, and a stale ACK arrives with the next poll, where the engine drops it
static int8_t voice_path = -1;		// 0 digital, 1 analog, -1 not set yet

static void voice_path_send(bool analog, bool wide)
{
	uint8_t pkt[SCT_ANALOG_PKT_BYTES];
	uint16_t n;

	if (!booted)
		return;
	if (analog) {
		uint8_t gains[SCT_ANALOG_GAINS] = { 0 };

		// The calibrated gains, when the calibration has them; a radio whose block is erased sends the defaults the
		// chip's own set-up holds (all zero: no gain adjust)
		uint32_t base = cal_base();

		if (base != 0)
			(void)d878uvii_nand_read_any(base + RF_BB_ANALOG_GAINS, gains, sizeof(gains), NULL);
		sct_pkt_analog(pkt, wide, gains);
		n = SCT_ANALOG_PKT_BYTES;
	} else {
		sct_pkt_digital(pkt);
		n = SCT_DIGITAL_PKT_BYTES;
	}
	port_lock(NULL);
	(void)port_send(pkt, n, NULL);
	port_unlock(NULL);
	voice_path = analog ? 1 : 0;
}

// hal_radio: an FM channel is being received, wide or narrow: the analog voice path, once per change
void d878uvii_modem_analog(bool wide)
{
	if (voice_path == 1)
		return;
	if (voice_path < 0 && !booted)
		return;		// the boot's own set-up stands for now: asked again at the next tune
	voice_path_send(true, wide);
}

// hal_radio: back to DMR, where the chip wants its own vocoder and layer 2 again
void d878uvii_modem_digital(void)
{
	if (voice_path == 0)
		return;
	if (voice_path < 0 && !booted)
		return;
	voice_path_send(false, false);
}

// A restart boots the chip, which comes back in its own mode: the voice path must go out again
void d878uvii_modem_voice_path_reset(void)
{
	voice_path = -1;
}

// board_t.modem_codec: the boot block the codec slot holds, the same check as the start's
const char *d878uvii_modem_codec(void)
{
	return crc32(__codec_slot, SCT_BOOT_BLOCK_BYTES) == BOOT_BLOCK_CRC32 ? "d878uvii-boot" : NULL;
}

bool d878uvii_modem_booting(void)
{
	return !boot_done;
}

uint8_t d878uvii_modem_boot_result(void)
{
	return (uint8_t)boot_result;
}

// The trims the baseband was set up with, for the diagnostics: the modulator gain word for each band, UHF first, and
// the slot timing as the calibration gave it
bool d878uvii_modem_trims(uint8_t gain[4], uint8_t *slot)
{
	if (lock == NULL)
		return false;
	memcpy(gain, mod_gain, 4);
	memcpy(slot, slot_timing, 8);
	return true;
}

#endif
