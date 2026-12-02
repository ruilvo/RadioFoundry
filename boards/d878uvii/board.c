// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D878UVII Plus: board descriptor, clocks and reset-time pin levels, key map
//
// A handheld: one receiver, 136-174 MHz and 400-480 MHz transmit, a 7.4 V pack, the SCT3258 baseband for DMR (it runs
// the vocoder itself), an AT1846S for FM, the RDA5802N for broadcast FM, GPS and the Plus model's Bluetooth module.
// docs/spec/hardware-d878uvii.md has the wiring.
#include "board.h"
#include "config.h"
#include "d878uvii.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#if CONFIG_DMR
#include "modem/sct/sct_dmr.h"
#endif
#if CONFIG_GPS
#include "gps_uart/gps_uart.h"
#endif
#if CONFIG_BCAST_FM
#include "bcast/rda5807m/rda5807m_hal.h"	// the shared tuner driver's hal_bcast_t
#endif
#if CONFIG_USB
#include "usb/usb_device.h"
#include "usb/usb_ncm.h"
#endif
#if CONFIG_NET_PPP
#include "hostlink/hostlink_ppp.h"
#endif
#include "FreeRTOS.h"
#include "semphr.h"

// The core takes this board's modem hooks and beep path only with their traits (hal_traits.h): a build without one
// would drop that hook without a word
#if !RFOUNDRY_PACKET_MODEM || !RFOUNDRY_NO_PCM
#error "set BOARD_PACKET_MODEM in board.mk and BOARD_NO_PCM in config.mk"
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
#if CONFIG_BCAST_FM
	{ 87500000, 108000000, false },		// the broadcast band, on the RDA5802N
#endif
};

// The vendor's four levels, rated 7 W on VHF and 6 W on UHF. Not measured on a bench yet
static const char *const power_names_vhf[] = { "1W", "2.5W", "5W", "7W" };
static const char *const power_names_uhf[] = { "1W", "2.5W", "4W", "6W" };
static const board_power_band_t power_bands[] = {
	{ 136000000u, 174000000u, power_names_vhf },
	{ 400000000u, 480000000u, power_names_uhf },
};

#if CONFIG_DMR_EMERGENCY
#define P2_LONG		ACT_EMERGENCY
#else
#define P2_LONG		ACT_POWER
#endif

// docs/ux/information-architecture.md 7.1. MENU confirms and EXIT goes back; the digits, * and # do what they do on
// every other radio. The four extra keys are the radio's own: P1 and P2 on the front, PF1 and PF2 on the side below the
// PTT, PF3 on top. Their defaults are the vendor's (monitor, power level, zone up and down, scan) and Settings > Keys
// and the codeplug reassign them
static const keymap_entry_t keymap[] = {
	{ KEY_MENU, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ KEY_EXIT, ACT_BACK, ACT_BACK, false, false, 0 },
	{ KEY_UP, ACT_NAV_UP, ACT_NAV_UP, false, true, 0 },
	{ KEY_DOWN, ACT_NAV_DOWN, ACT_NAV_DOWN, false, true, 0 },
	{ KEY_STAR, ACT_QUICK, ACT_QUICK, false, false, '*' },
	{ KEY_HASH, ACT_CONTEXT, ACT_CONTEXT, false, false, '#' },
	{ KEY_0, ACT_DIGIT_0, ACT_DIGIT_0, false, false, 0 },
	{ KEY_1, ACT_DIGIT_1, ACT_DIGIT_1, false, false, 0 },
	{ KEY_2, ACT_DIGIT_2, ACT_DIGIT_2, false, false, 0 },
	{ KEY_3, ACT_DIGIT_3, ACT_DIGIT_3, false, false, 0 },
	{ KEY_4, ACT_DIGIT_4, ACT_DIGIT_4, false, false, 0 },
	{ KEY_5, ACT_DIGIT_5, ACT_DIGIT_5, false, false, 0 },
	{ KEY_6, ACT_DIGIT_6, ACT_DIGIT_6, false, false, 0 },
	{ KEY_7, ACT_DIGIT_7, ACT_DIGIT_7, false, false, 0 },
	{ KEY_8, ACT_DIGIT_8, ACT_DIGIT_8, false, false, 0 },
	{ KEY_9, ACT_DIGIT_9, ACT_DIGIT_9, false, false, 0 },
	{ KEY_P1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ KEY_P2, ACT_POWER, P2_LONG, false, false, 0 },
	{ KEY_PF1, ACT_ZONE_UP, ACT_ZONE_UP, false, false, 0 },
	{ KEY_PF2, ACT_ZONE_DOWN, ACT_ZONE_DOWN, false, false, 0 },
	{ KEY_PF3, ACT_SCAN, ACT_SCAN, false, false, 0 },
	{ KEY_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
#if CONFIG_BT_PTT
	// The Bluetooth hand mic's Monitor key: held from its press to its release, as P1 does
	{ KEY_BT_MONITOR, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
#endif
};

// Reassignable in Settings > Keys and the codeplug (core/input/keyassign.h), named as printed
static const uint8_t side_keys[] = { KEY_P1, KEY_P2, KEY_PF1, KEY_PF2, KEY_PF3 };
static const char *const side_key_names[] = { "P1", "P2", "PF1", "PF2", "PF3" };

#if CONFIG_DEBUGLINK && CONFIG_BT_PTT
// The board's own debug link keys, the "board" section: the Bluetooth module's side of the radio
static bool view_line(uint8_t i, char *buf, uint8_t len)
{
	return d878uvii_bt_view_line(i, buf, len);
}
#endif

const board_t board = {
	.name = BOARD_T_NAME,
	.caps = CAP_KEYPAD | CAP_ENCODER | CAP_VOLUME_POT | CAP_LED_RGB | (CONFIG_DMR ? CAP_DMR : 0) |
		(CONFIG_DMR ? CAP_MODEM_VOICE : 0) | (CONFIG_GPS ? CAP_GPS : 0) | (CONFIG_BCAST_FM ? CAP_BCAST_FM : 0),
#if CONFIG_DMR
	.dmr = &sct_dmr_modem,	// start() fails until the baseband has booted: FM only without the boot block
	.modem_codec = d878uvii_modem_codec,
	.boot_busy = d878uvii_modem_booting,
#endif
#if CONFIG_GPS
	.gps = &mcu_gps,	// CAP_GPS: the module is fitted, but say so only once it has been heard
#endif
	.bands = bands,
	.band_count = sizeof(bands) / sizeof(bands[0]),
	.power_count = sizeof(power_names_vhf) / sizeof(power_names_vhf[0]),
	.power_names = power_names_vhf,
	.power_bands = power_bands,
	.power_band_count = sizeof(power_bands) / sizeof(power_bands[0]),
	.power_default = 2,
	.display = &d878uvii_display,
	.input = &d878uvii_input,
	.keymap = keymap,
	.keymap_len = sizeof(keymap) / sizeof(keymap[0]),
	.side_keys = side_keys,
	.side_key_names = side_key_names,
	.side_key_count = sizeof(side_keys),
	.text_star_space = true,	// the AnyTone keypads' convention (hal_board.h)
	.radio = &d878uvii_radio,
	.power = &d878uvii_power,
	.chip_reg = d878uvii_chip_reg,
	.chip_reg_bytes = d878uvii_chip_reg_bytes,
#if CONFIG_BCAST_FM
	.bcast = &rda5807m_hal,
#endif
#if CONFIG_USB
	.host_port = &usb_cdc_stream,	// the debug link, CPS and the hotspot's MMDVM on the USB serial port
#if CONFIG_NET_PPP
	.netif = &hostlink_ppp_netif,	// PPP on the USB serial port, the network adapter under it (board_init)
#elif CONFIG_USB_NETWORK
	.netif = &usb_ncm_netif,
#endif
#endif
	.system = &mcu_system,
#if CONFIG_NAND_STORAGE
	.flash = &d878uvii_flash,
#endif
	// A 7.4 V pack behind a 4:1 divider: warn at 6.85 V (3.43 V a cell) and refuse to transmit below 6.45 V
	.battery_low_mv = 6850,
	.battery_critical_mv = 6450,
#if CONFIG_DIAG
	.diag_line = d878uvii_diag_line,
	.diag_reset = d878uvii_diag_reset,
#endif
#if CONFIG_DEBUGLINK && CONFIG_BT_PTT
	.view_line = view_line,
#endif
};

// The 12 MHz crystal to 120 MHz
#define CRYSTAL_HZ	12000000u
#define CORE_HZ		120000000u

// The LCD's data bus and the key matrix's rows are the same eight pins, so both take this lock
static SemaphoreHandle_t bus_mutex;

void d878uvii_bus_lock(void)
{
	if (bus_mutex) {
		xSemaphoreTakeRecursive(bus_mutex, portMAX_DELAY);
	}
}

void d878uvii_bus_unlock(void)
{
	if (bus_mutex) {
		xSemaphoreGiveRecursive(bus_mutex);
	}
}

// Transmitter off: both PA gates low, the drive DAC at 0 (radio_d878uvii.c)
void board_rf_safe(void)
{
	d878uvii_rf_safe();
}

void board_early_init(void)
{
	mcu_clock_init(CRYSTAL_HZ, CORE_HZ);
	// The hold on the power rail is asserted before anything else can relax it: without it the radio falls off the
	// moment the knob's own contact stops carrying it, which is mid-start
	mcu_pin_out(PIN_POWER_HOLD, true, false);
	// PA13 and PA14 are keys and PB3/PB4 are the RF bus, so the SWJ port is off for good: no debugger, and no key
	// that a debug probe can hold down. The bootloader is entered from the power-on key combination instead
	mcu_swd_release();
	// The PA and its supply stay off from the first instruction: a full PA into no antenna is worse than a radio that
	// boots slowly
	mcu_pin_out(PIN_PA_ENABLE, false, false);
	mcu_pin_out(PIN_TX_ENABLE, false, false);
	mcu_dac_write(0, 0);
	// Normal drive on the lines whose circuits were designed for it
	mcu_pin_drive_normal(PIN_KEY_COL0);
	mcu_pin_drive_normal(PIN_KEY_COL1);
	mcu_pin_drive_normal(PIN_KEY_COL2);
	mcu_pin_drive_normal(PIN_KEY_PF1);
	mcu_pin_drive_normal(PIN_KEY_PF2);
	mcu_pin_drive_normal(PIN_PTT);
	mcu_pin_drive_normal(PIN_RF_SCLK);
	mcu_pin_drive_normal(PIN_RF_SDIO);
	mcu_pin_drive_normal(PIN_RF_SEN);
	mcu_pin_drive_normal(PIN_POWER_HOLD);
	mcu_pin_drive_normal(PIN_USB_PULLUP);
	mcu_pin_drive_normal(PIN_LCD_RD);
	mcu_pin_drive_normal(PIN_BACKLIGHT);
}

void board_init(void)
{
	bus_mutex = xSemaphoreCreateRecursiveMutex();
	// The power hold first, then the battery and volume inputs and the backlight: nothing else sets them up
	d878uvii_power.init();
	d878uvii_nand_init();
#if CONFIG_NAND_STORAGE
	// The core's storage: mounted before storage_init reads it. Without it the radio runs on the default settings
	d878uvii_flash.init();
#endif
#if CONFIG_DMR
	d878uvii_modem_init();
#endif
#if CONFIG_BT_PTT
	d878uvii_bt_init();
#endif
}
