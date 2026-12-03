// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus board internals shared between its files
//
// The board's own key bits, named as the radio prints them: P1 and P2 on the front, PF1 and PF2 on the side and PF3 on
// top. docs/spec/hardware-d878uvii.md 3.2 has the matrix.
#ifndef D878UVII_H
#define D878UVII_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"

extern const hal_display_t d878uvii_display;
extern const hal_input_t d878uvii_input;
extern const hal_power_t d878uvii_power;
extern const hal_radio_t d878uvii_radio;
// The broadcast FM receiver is the shared RDA580x driver (drivers/bcast/rda580x), attached in radio_d878uvii.c;
// board.c hands the core its rda580x_hal directly
enum {
	KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
	KEY_STAR, KEY_HASH,
	KEY_UP, KEY_DOWN, KEY_MENU, KEY_EXIT, KEY_P1, KEY_P2,	// the key matrix
	KEY_PTT, KEY_PF1, KEY_PF2, KEY_PF3,			// the microphone line and the three other keys
	KEY_BT_MONITOR,		// the Bluetooth hand mic's Monitor key (bt_d878uvii.c)
	KEY_COUNT
};
_Static_assert(KEY_COUNT <= 32, "the key scan is a 32-bit mask");

// The LCD's data bus PE7..PE14 is the key matrix's rows, so the keypad scan and every display write take one lock
// (board_init's). Any task; a scan holds it for a few microseconds
void d878uvii_bus_lock(void);
void d878uvii_bus_unlock(void);

// LCD backlight, 0..100 %: TIMER7 channel 1's complementary output on PB0 (power_d878uvii.c). Any task
void d878uvii_backlight(uint8_t percent);

// The panel revision, read off PB11 before the display takes that pin as its reset line (display_d878uvii.c). The two
// panels in the field want different backlight duty tables (power_d878uvii.c)
bool d878uvii_panel_variant(void);

// --- Radio (radio_d878uvii.c) ---
// board_rf_safe's part: the PA gates low and the drive DAC at 0. Plain register writes only
void d878uvii_rf_safe(void);
// board.chip_reg: the AT1846S (chip 0); writes go through the shared driver's cache, reads to the chip
bool d878uvii_chip_reg(uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
int d878uvii_chip_reg_bytes(uint8_t chip, uint8_t page, uint8_t reg, const uint8_t *data, uint8_t n, uint8_t *out,
			    uint8_t cap);
// The volume knob, applied to the AT1846S's receive volume step (hal_radio_t.volume does the same)
void d878uvii_radio_volume(uint8_t percent);
// The DMR bursts the PA gate switched on and the key-ups it refused with the burst line already high (diag)
void d878uvii_pa_counts(uint32_t *bursts, uint32_t *refused);
void d878uvii_pa_counts_reset(void);
uint32_t d878uvii_burst_edges(void);	// level changes of the baseband's burst line seen (the modem's burst_edges)
// The receiver's raw readings as the last status() read them, for the diagnostics
void d878uvii_rx_raw(uint16_t *rssi, uint16_t *noise, bool *signal);
// The tone and DTMF path's audio input select (the AT1846S's modulator in FM transmit); false when the radio isn't keyed
bool d878uvii_line_in(bool on);
// The Bluetooth module's supply may change now: not while the radio is keyed, since the module shares the microphone
// and speaker lines (bt_d878uvii.c)
bool d878uvii_bt_quiet(void);
// The GPS module's supply (the RF chip's GPIO2). Nothing to switch yet: see radio_d878uvii.c
void d878uvii_gps_power(bool on);
// The factory calibration: present, and which of the two copies it came from ('A', 'B' or 0)
bool d878uvii_cal_present(void);
char d878uvii_cal_copy(uint8_t *fqca);
#if CONFIG_BCAST_FM
// The tuner that answered at init, for the diagnostics (radio_d878uvii.c): false when nothing did
bool d878uvii_bc_present(void);
#endif
#if CONFIG_VOX
uint8_t d878uvii_mic_level(void);	// hal_power_t.mic_level, 0..100
#endif
// The frequency and power level of the transmission in progress: the baseband's per-transmission trims follow both
// (radio_d878uvii.c keeps them; modem_d878uvii.c reads them)
uint32_t d878uvii_tx_hz(void);
uint8_t d878uvii_tx_power(void);
// PB9's tone line (tone_d878uvii.c): off, whatever was playing on it (a DTMF digit, an FM tone, the air tap)
void d878uvii_tone_stop(void);
#if CONFIG_DTMF
// The DTMF pair on PB9: start, or change to, low_hz + high_hz
void d878uvii_dtmf_start(uint16_t low_hz, uint16_t high_hz);
#endif
#if CONFIG_FM_TX_TONES
// FM transmit's tones (hal_radio_t.tx_tone / tx_tone_key): a single tone on PB9 in place of the microphone, 0 for the
// microphone again; and the same tone keyed on and off without giving the microphone back (a silent carrier)
bool d878uvii_tx_tone(uint16_t hz);
bool d878uvii_tx_tone_key(bool down);
#endif
#if CONFIG_BEEP
void d878uvii_tone_beep(uint16_t hz, uint8_t level);	// hal_radio_t.beep_tone (tone_d878uvii.c)
// The amplifier up for a beep (tone_d878uvii.c calls it): a beep comes from the tone line straight into the amplifier,
// so the route (the codec's output) stays as the receive path left it
void d878uvii_beep_amp(bool on);
#endif

// --- SPI NAND (nand_d878uvii.c) ---
// RadioFoundry's own block ranges, the only blocks it programs or erases, in the 256 MB the radio's own data doesn't use:
// the top 32 blocks (4 MB) for the core's sectors, and the 224 blocks below them for the ID database (24 MB of data and
// 32 spare blocks). The factory calibration at 0x02F60000 sits far below both and is never written.
// The two block numbers are where those ranges start on the 2 Gbit part the radio was brought up on; the driver puts
// them at the top of whatever is fitted, so a radio with the smaller 1 Gbit part keeps them inside its own chip
#define D878UVII_NAND_RFOUNDRY_FIRST	2016u
#define D878UVII_NAND_RFOUNDRY_BLOCKS	32u
#define D878UVII_NAND_IDDB_FIRST	1792u
#define D878UVII_NAND_IDDB_BLOCKS	224u
#define D878UVII_NAND_IDDB_LOGICAL	192u	// logical blocks: 24 MB
bool d878uvii_nand_init(void);
bool d878uvii_nand_ready(void);
uint16_t d878uvii_nand_id(void);	// manufacturer << 8 | device, 0 if nothing answered
// Blocks the chip has, as its parameter page states it (or the 2 Gbit part the board knows): 0 when nothing says, and
// then nothing is read or written, since a capacity guessed wrong reads or programs another block's data
uint16_t d878uvii_nand_blocks(void);
bool d878uvii_nand_read(uint32_t addr, void *buf, uint32_t len);
// The same with a page whose ECC failed passed on (spi_nand_read_any): the factory calibration's first page reads so
bool d878uvii_nand_read_any(uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed);
// The NAND's mutex (recursive): taken by every function here, and by the storage around each whole operation
void d878uvii_nand_lock(void);
void d878uvii_nand_unlock(void);
#if CONFIG_NAND_STORAGE
#include "flash/nand_sectors/nand_sectors.h"
#include "hal_flash.h"
extern const nand_dev_t d878uvii_nand_dev;	// the sectors' range
extern const nand_dev_t d878uvii_nand_iddb_dev;	// the ID database's range (drivers/flash/nand_blocks)
extern hal_flash_t d878uvii_flash;		// flash_d878uvii.c
bool d878uvii_flash_init(void);
#include "flash/nand_blocks/nand_blocks.h"
void d878uvii_flash_ext_stats(nand_blocks_stats_t *st);	// the ID database's range
#endif

// --- The SCT3258 baseband (modem_d878uvii.c) ---
#if CONFIG_DMR
bool d878uvii_modem_init(void);
void d878uvii_modem_lock(void);
void d878uvii_modem_unlock(void);
// The chip's identity answers: product, hardware and software versions, the customer ID and serial (Q_* from sct_host.h)
enum { D878UVII_SCT_PRO, D878UVII_SCT_HW, D878UVII_SCT_SW, D878UVII_SCT_CID, D878UVII_SCT_IDENTITY };
int d878uvii_modem_identity(uint8_t q, const uint8_t **d);
// board.chip_reg chip 1: the host port's own fields (frame types and ids, sct_host.h)
bool d878uvii_modem_field(uint8_t type, uint8_t id, uint32_t *val, bool write);
int d878uvii_modem_field_bytes(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, uint8_t *out, uint8_t cap);
void d878uvii_modem_carrier(bool carrier);	// the radio task saw (or lost) a carrier
bool d878uvii_modem_synced(void);		// DMR sync heard
const char *d878uvii_modem_codec(void);		// the calibration profile's name once the boot block's CRC matches
bool d878uvii_modem_booting(void);		// a boot is in progress (board.boot_busy)
uint8_t d878uvii_modem_boot_result(void);	// sct_boot_result_t, for the diagnostics
// The trims the baseband was set up with: the modulator gain word for each band (UHF first) and the slot timing. False
// when the modem was never set up
bool d878uvii_modem_trims(uint8_t gain[4], uint8_t *slot);
// The baseband's voice path: an FM channel carries its audio through the analog one, DMR through its own vocoder. The
// radio calls these from its rx() and set_mode(), which run in the radio task; a send is dropped while the chip boots
void d878uvii_modem_analog(bool wide);
void d878uvii_modem_digital(void);
// A restart booted the chip back into its own mode: the next analog or digital call sends the path again
void d878uvii_modem_voice_path_reset(void);
#endif

// --- Bluetooth (bt_d878uvii.c), with CONFIG_BT_PTT. Input task ---
#if CONFIG_BT_PTT
typedef struct {
	const char *state;	// the session's state as text
	const char *module;	// the module's version line, "" when it never answered
	const char *board;	// the APRS add-on board's version line, "" when there is none
	uint32_t aprs, aprs_bad;	// APRS frames the board relayed, FCS good and bad
	uint32_t restarts;	// supply restarts the session made
} d878uvii_bt_diag_t;
void d878uvii_bt_init(void);
uint32_t d878uvii_bt_scan(void);		// key bits from the module
void d878uvii_bt_stats(hal_bt_stats_t *st);
void d878uvii_bt_diag(d878uvii_bt_diag_t *d);
void d878uvii_bt_enable(bool on);
bool d878uvii_bt_linked(void);			// a link is up (the radio may quiet the module)
void d878uvii_bt_off(void);			// the radio cut the module's supply for a transmission
void d878uvii_bt_power_off(void);		// the radio's last step: the module's rail down
#if CONFIG_DEBUGLINK
bool d878uvii_bt_view_line(uint8_t i, char *buf, uint8_t len);	// the board view's bt.* keys
#endif
#endif

// --- GPS (gps_d878uvii.c) ---
void d878uvii_gps_init(void);

// Diagnostics page lines (diag_d878uvii.c)
bool d878uvii_diag_line(uint8_t i, char *buf, uint8_t len);
void d878uvii_diag_reset(void);

#endif
