// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus diagnostics page lines: the raw readings a bring-up needs. The baseband's boot result and DMR
// counters, the key scan's mask and the side keys' levels, the battery and the volume pot, the NAND's ID and which
// calibration copy the radio found, the DMR PA gate's bursts, the GPS receiver's sentences, the broadcast tuner,
// the AT1846S's raw signal readings, the ID database's NAND range, the baseband's versions and identity, and the
// Bluetooth module's state. Each line keeps its number whatever is built.
#include <stddef.h>
#include "d878uvii.h"
#include "pins.h"
#include "mcu_io.h"
#include "config.h"
#if CONFIG_GPS
#include "gps_uart/gps_uart.h"
#endif
#if CONFIG_DMR
#include "modem/sct/sct_dmr.h"
#endif

#if CONFIG_DIAG

#define DIAG_LINES	14u

typedef struct {
	char *p, *end;
} out_t;

static void put(out_t *o, const char *s)
{
	while (*s && o->p < o->end) {
		*o->p++ = *s++;
	}
}

static void put_u(out_t *o, uint32_t v)
{
	char t[11];
	int n = 0;

	do {
		t[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v && n < 10);
	while (n && o->p < o->end) {
		*o->p++ = t[--n];
	}
}

static void put_x(out_t *o, uint32_t v, int digits)
{
	for (int i = digits - 1; i >= 0 && o->p < o->end; i--) {
		*o->p++ = "0123456789ABCDEF"[(v >> (4 * i)) & 0xF];
	}
}

#if CONFIG_DMR
// sct_boot_result_t in order (drivers/modem/sct/sct_host.h)
static const char *boot_name(uint8_t r)
{
	static const char *const names[] = { "ok", "no block", "bus", "no app", "silent", "no voice" };

	return r < sizeof(names) / sizeof(names[0]) ? names[r] : "?";
}

// A text answer from the baseband: printable characters up to a NUL, trailing spaces dropped; "?" for none
static void put_text(out_t *o, int q)
{
	const uint8_t *d = NULL;
	int n = d878uvii_modem_identity((uint8_t)q, &d);

	while (n > 0 && (d[n - 1] == ' ' || d[n - 1] == 0)) {
		n--;
	}
	if (n <= 0) {
		put(o, "?");
		return;
	}
	for (int k = 0; k < n && d[k] != 0 && o->p < o->end; k++) {
		uint8_t c = d[k];
		*o->p++ = c >= 0x20 && c < 0x7F ? (char)c : '.';
	}
}

// BCD bytes from..to of the customer ID answer, two digits each
static void put_bcd(out_t *o, int from, int to)
{
	const uint8_t *d = NULL;

	if (d878uvii_modem_identity(D878UVII_SCT_CID, &d) < to) {
		put(o, "?");
		return;
	}
	for (int k = from; k < to; k++) {
		put_x(o, d[k], 2);
	}
}
#endif

bool d878uvii_diag_line(uint8_t i, char *buf, uint8_t len)
{
	if (len == 0 || i >= DIAG_LINES) {
		return false;
	}
	out_t o = { buf, buf + len - 1 };
	switch (i) {
	case 0:
		put(&o, "bb ");
#if CONFIG_DMR
		put(&o, boot_name(d878uvii_modem_boot_result()));
		{
			// The last CARRIER_READY, how many went and the re-arms, the frames reported and those after an FEC error
			sct_dmr_stats_t st;

			sct_dmr_get_stats(&st);
			put(&o, " cr ");
			put_u(&o, st.carrier);
			put(&o, "/");
			put_u(&o, st.carrier_sent);
			put(&o, "/");
			put_u(&o, st.carrier_rearms);
			put(&o, " rx ");
			put_u(&o, st.rx_frames);
			put(&o, " fec ");
			put_u(&o, st.rx_fec);
			put(&o, " uns ");
			put_u(&o, st.rx_unsupported);
		}
#else
		put(&o, "-");
#endif
		break;
	case 1:
		// The scan's mask (bit n = KEY_n) and the side keys' own levels, 1 = pressed
		put(&o, "keys ");
		put_x(&o, d878uvii_input.scan(), 8);
		put(&o, " ptt ");
		put_u(&o, !mcu_pin_read(PIN_PTT));
		put(&o, " pf ");
		put_u(&o, !mcu_pin_read(PIN_KEY_PF1));
		put_u(&o, !mcu_pin_read(PIN_KEY_PF2));
		break;
	case 2:
		put(&o, "bat ");
		put_u(&o, d878uvii_power.battery_mv());
		put(&o, " ");
		put_u(&o, d878uvii_power.battery_pct());
		put(&o, " vol ");
		put_u(&o, mcu_adc_read(ADC_VOL));
		put(&o, " off ");
		put_u(&o, mcu_pin_read(PIN_POWER_KNOB_OFF));
		break;
	case 3: {
		uint8_t fqca = 0;
		char copy = d878uvii_cal_copy(&fqca);

		put(&o, "flash nand ");
		put_x(&o, d878uvii_nand_id(), 4);
		put(&o, " ");
		put_u(&o, d878uvii_nand_blocks());
		put(&o, "b");
		put(&o, copy == 'A' ? " cal A" : copy == 'B' ? " cal B" : " cal none");
		break;
	}
	case 4: {
		// Bursts the gate switched the PA on for, key-ups refused with the burst line already high, and every level
		// change of the line seen
		uint32_t bursts, refused;

		d878uvii_pa_counts(&bursts, &refused);
		put(&o, "burst ");
		put_u(&o, bursts);
		put(&o, " ref ");
		put_u(&o, refused);
		put(&o, " ed ");
		put_u(&o, d878uvii_burst_edges());
		break;
	}
	case 5:
#if CONFIG_GPS
		{
			uint32_t good, bad, bytes;

			mcu_gps_counts(&good, &bad, &bytes);
			put(&o, mcu_gps_present() ? "gps yes " : "gps no ");
			put_u(&o, good);
			put(&o, "/");
			put_u(&o, bad);
			put(&o, " b");
			put_u(&o, bytes);
		}
#else
		put(&o, "gps not built");
#endif
		break;
	case 6:
		put(&o, "bc ");
#if CONFIG_BCAST_FM
		{
			uint16_t id = 0;
			bool on = d878uvii_bc_id(&id);

			put(&o, on ? "rda id " : "none");
			if (on) {
				put_x(&o, id, 4);
			}
		}
#else
		put(&o, "-");
#endif
		break;
	case 7: {
		// The AT1846S's raw RSSI and noise and its squelch flag, then the baseband's DMR sync
		uint16_t rssi, noise;
		bool signal;

		d878uvii_rx_raw(&rssi, &noise, &signal);
		put(&o, "rssi ");
		put_u(&o, rssi);
		put(&o, " nz ");
		put_u(&o, noise);
		put(&o, signal ? " sig" : " -");
#if CONFIG_DMR
		put(&o, d878uvii_modem_synced() ? " sync" : " -");
#endif
		break;
	}
	case 8: {
		// The ID database's NAND range (nand-blocks.md): logical blocks holding data, spare blocks, bad blocks, and
		// pages lost (unreadable when copied); "off" when it didn't mount (foreign data in it, the stats' first block)
		put(&o, "iddb ");
#if CONFIG_NAND_STORAGE
		nand_blocks_stats_t st;

		d878uvii_flash_ext_stats(&st);
		if (st.status == NAND_BLOCKS_MOUNTED) {
			put_u(&o, st.blocks_used);
			put(&o, " free ");
			put_u(&o, st.blocks_free);
			put(&o, " bad ");
			put_u(&o, st.blocks_bad);
			put(&o, " lost ");
			put_u(&o, st.lost);
		} else {
			put(&o, "off ");
			put_u(&o, st.status);
			put(&o, " ");
			put_u(&o, st.foreign_block);
		}
#else
		put(&o, "-");
#endif
		break;
	}
	case 9:
		// The baseband's software and hardware versions and product as it reports them
		put(&o, "sct sw ");
#if CONFIG_DMR
		put_text(&o, D878UVII_SCT_SW);
		put(&o, " hw ");
		put_text(&o, D878UVII_SCT_HW);
		put(&o, " ");
		put_text(&o, D878UVII_SCT_PRO);
#else
		put(&o, "-");
#endif
		break;
	case 10:
		// The baseband's customer ID and serial number
		put(&o, "sct id ");
#if CONFIG_DMR
		put_bcd(&o, 0, 3);
		put(&o, " sn ");
		put_bcd(&o, 3, 8);
#else
		put(&o, "-");
#endif
		break;
	case 11:
		// The Bluetooth module: its state, its version and the APRS board's, the board's frames (FCS good / bad), and
		// the supply restarts the probe made
		put(&o, "bt ");
#if CONFIG_BT_PTT
		{
			d878uvii_bt_diag_t bt;

			d878uvii_bt_diag(&bt);
			put(&o, bt.state);
			put(&o, " ");
			put(&o, bt.module != NULL && bt.module[0] != '\0' ? bt.module : "-");
			if (bt.board != NULL && bt.board[0] != '\0') {
				put(&o, " ");
				put(&o, bt.board);
				put(&o, " a");
				put_u(&o, bt.aprs);
				put(&o, "/");
				put_u(&o, bt.aprs_bad);
			}
			put(&o, " r");
			put_u(&o, bt.restarts);
		}
#else
		put(&o, "-");
#endif
		break;
	case 12:
		// What the calibration gave the baseband: the modulator gain word for each band, UHF first, and the slot
		// timing it was set up with. A gain of 0800 is the chip's own 0 dB, which is what goes out without one
		put(&o, "bcal mg ");
#if CONFIG_DMR
		{
			uint8_t gain[4], slot[8];

			if (d878uvii_modem_trims(gain, slot)) {
				put_x(&o, (uint32_t)(gain[0] << 8 | gain[1]), 4);
				put(&o, " ");
				put_x(&o, (uint32_t)(gain[2] << 8 | gain[3]), 4);
				put(&o, " st ");
				for (int b = 0; b < 8; b++) {
					put_x(&o, slot[b], 2);
				}
			} else {
				put(&o, "-");
			}
		}
#else
		put(&o, "-");
#endif
		break;
	default:
		// The AT1846S's own registers as the driver last left them: the state, the reference clock word and the receive
		// volume step
		put(&o, "rf 30 ");
		{
			uint32_t v = 0;

			if (d878uvii_chip_reg(0, 0, 0x30, &v, false)) {
				put_x(&o, v, 4);
			} else {
				put(&o, "?");
			}
			put(&o, " 04 ");
			if (d878uvii_chip_reg(0, 0, 0x04, &v, false)) {
				put_x(&o, v, 4);
			} else {
				put(&o, "?");
			}
			put(&o, " 44 ");
			if (d878uvii_chip_reg(0, 0, 0x44, &v, false)) {
				put_x(&o, v, 4);
			} else {
				put(&o, "?");
			}
			// The RF board's band path: a receive and a transmit pin each (hardware-d878uvii.md 7)
			put(&o, " 1f ");
			if (d878uvii_chip_reg(0, 0, 0x1F, &v, false)) {
				put_x(&o, v, 4);
			} else {
				put(&o, "?");
			}
		}
		break;
	}
	*o.p = '\0';
	return true;
}

void d878uvii_diag_reset(void)
{
#if CONFIG_DMR
	d878uvii_pa_counts_reset();
#endif
}

#endif
