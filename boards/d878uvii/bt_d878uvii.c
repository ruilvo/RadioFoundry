// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D878UVII Plus Bluetooth: the module on UART4 (PC10 TX, PC11 RX), 115200 8N1, its AT lines read by drivers/input/bt_at
// and its life (probe, restart, set-up, on and off) run by bt_at_session.h from the key scan. The module's supply is PA1,
// high. The Plus model's module sits behind the APRS add-on board, which relays both ways and switches the module on
// itself (AT+BTON); that board also needs its wake frame before it answers anything, sent here while the module starts.
// A radio whose probe gets no line has its supply cut for a moment and is probed again once; still nothing is a model
// without the module, until the user asks for it again. Pairing and audio aren't written: the module keeps the pairings made
// before. The module loads the microphone line, so the session acts, and the supply changes, only while no audio path is
// live (d878uvii_bt_quiet) and a hold-off after one was (bt_at_session_may); the user's off only ignores the module, so
// the levels the radio was calibrated with (module on) hold. The radio's
// own cut for a P25 or NXDN transmission (d878uvii_bt_off) restarts the module when tx_off restores the supply; the
// session is told (bt_at_session_restored) and checks the module afterwards without restarting it again
#include "config.h"
#include "d878uvii.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "input/bt_at/bt_at_session.h"
#if CONFIG_DEBUGLINK
#include "debuglink/dl_fmt.h"	// the board view's lines (d878uvii_bt_view_line)
#endif

#if CONFIG_BT_PTT

#define BT_BAUD			115200u
#define BT_IRQ_PRIORITY		6
// The hand mic asks "+BT MIC" in its tunnel and takes this answer as a radio being there
#define BT_MIC_ANSWER		"+RADIO OK"

static bt_at_t bt;
static bt_at_session_t ses;
static uint32_t offs;

// The module's supply: PA1, high = on. The module loads the microphone line, so the session only asks for a change when
// no audio path is live; there is no second gate here
static bool bt_supply(bool on)
{
	mcu_pin_out(PIN_BT_POWER, on, false);
	return true;
}

static int8_t supply = 1;		// what d878uvii_bt_supply last set: on from power-on
static int8_t supply_want = -1;		// a supply change the session asked for, not applied yet (-1: none)
static volatile bool want_on = true;	// the user's setting (d878uvii_bt_enable)
static volatile bool cut;		// the radio cut the supply for a transmission (d878uvii_bt_off), not yet told

void MCU_UART4_HANDLER(void)
{
	int32_t c = mcu_uart_take(MCU_UART4);
	if (c == MCU_UART_ERROR) {
		bt_at_error(&bt);
	} else if (c != MCU_UART_NONE) {
		bt_at_byte(&bt, (uint8_t)c);
	}
}

void d878uvii_bt_init(void)
{
	bt_at_init(&bt);
	bt_at_session_init(&ses, want_on, hal_millis());
	bt_supply(true);		// the rail this board switches for the module: PA1, high
	mcu_pin_rx(PIN_BT_RX, BT_RX_AF, MCU_PULL_UP);
	mcu_pin_af(PIN_BT_TX, BT_TX_AF, false);
	mcu_uart_start(MCU_UART4, BT_BAUD, true);
	NVIC_SetPriority(MCU_UART4_IRQn, BT_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_UART4_IRQn);
}

static void send(const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		mcu_uart_put(MCU_UART4, (uint8_t)s[i]);
	}
}

// The bridge board on this link holds its Bluetooth half asleep until it hears its wake frame: three bytes, a few
// times before it answers anything, and it forgets them when its supply comes back. So the frame goes out whenever the
// session is waiting for the module to start, not once at power-on: a restart has to send it again. A radio without the
// board hears nothing either way
#define BT_WAKE_BYTES		3u
#define BT_WAKE_GAP_MS		100u
#define BT_WAKE_TIMES		6u	// within the session's start-up wait (BT_AT_BOOT_MS)
static const uint8_t bt_wake[BT_WAKE_BYTES] = { 0xEEu, 0x01u, 0x06u };
static uint32_t wake_t;
static uint8_t wake_n;
static uint8_t wake_state;	// the session state wake_n counts in

static void wake_board(uint32_t now)
{
	if (wake_n >= BT_WAKE_TIMES || (wake_n != 0 && now - wake_t < BT_WAKE_GAP_MS)) {
		return;
	}
	for (size_t i = 0; i < BT_WAKE_BYTES; i++) {
		mcu_uart_put(MCU_UART4, bt_wake[i]);
	}
	wake_n++;
	wake_t = now;
}

// From the key scan: the session's next step, then PTT and Monitor while Bluetooth is on
uint32_t d878uvii_bt_scan(void)
{
	uint32_t now = hal_millis();
	char head[BT_AT_SEND_HEADER];
	if (supply_want >= 0 && bt_supply(supply_want != 0)) {
		supply = supply_want;	// late: the session's wait counts from now
		supply_want = -1;
		ses.t = now;
	}
	// Nothing changes while audio plays or a transmission runs, nor for a hold-off after, nor before a supply
	// change is through
	bool quiet = d878uvii_bt_quiet();
	if (cut && quiet) {
		cut = false;		// quiet: no bt_cut, so tx_off has restored the supply
		bt_at_session_restored(&ses, now);
	}
	if (ses.state != wake_state) {
		wake_state = ses.state;
		wake_n = 0;		// a new state: a module starting now needs the frame again
	}
	if (wake_state == BT_AT_S_BOOT && quiet) {
		wake_board(now);
	}
	bool tick = bt_at_session_may(&ses, quiet, now) && supply_want < 0;
	bt_at_do_t d = { NULL, -1 };
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	if (tick) {
		bt_at_session_enable(&ses, &bt, want_on, now);
		d = bt_at_session_tick(&ses, &bt, now);
	}
	bool on = bt_at_session_on(&ses);
	if (!on) {
		bt_at_release(&bt);	// nothing held over from before it went off
		bt.links = 0;
		bt.data_link = false;
		bt.detents = 0;
	}
	bool hello = on && bt.mic_hello;
	bt.mic_hello = false;
	if (hello) {
		bt_at_send_header(&bt, head, (uint16_t)(sizeof(BT_MIC_ANSWER) - 1u));
	}
	bool ptt = bt_at_ptt(&bt);
	bool monitor = bt.monitor;
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	if (d.cmd != NULL) {
		// Audio may have gone live since the check above (the radio task runs first): then not now. What is left
		// is a transmission keyed within the send itself, about 1.5 ms
		if (d878uvii_bt_quiet()) {
			send(d.cmd, strlen(d.cmd));
		} else {
			bt_at_session_unsent(&ses);
		}
	}
	if (hello) {
		send(head, sizeof(head));
		send(BT_MIC_ANSWER, sizeof(BT_MIC_ANSWER) - 1u);
	}
	if (d.supply >= 0 && d.supply != supply) {
		if (bt_supply(d.supply != 0)) {
			supply = d.supply;
		} else {
			supply_want = d.supply;	// keying or audio began since the check: at the next scan that may
		}
	}
	if (!on) {
		return 0;
	}
	return (ptt ? 1u << KEY_PTT : 0u) | (monitor ? 1u << KEY_BT_MONITOR : 0u);
}

// The hand mic's channel knob steps, for the encoder's count (input_d878uvii.c). Taken either way, so a step that came in
// after the key scan cleared them doesn't turn the channel while Bluetooth is off or being set up
int8_t d878uvii_bt_detents(void)
{
	NVIC_DisableIRQ(MCU_UART4_IRQn);
	int8_t d = bt_at_detents(&bt);
	NVIC_EnableIRQ(MCU_UART4_IRQn);
	return bt_at_session_on(&ses) ? d : 0;
}

// Settings > Connections > Bluetooth (hal_input_t.bt_enable), from the UI task: the key scan takes it
void d878uvii_bt_enable(bool on)
{
	want_on = on;
}

void d878uvii_bt_stats(hal_bt_stats_t *st)
{
	st->present = bt.present;
	st->ptt = bt_at_ptt(&bt);
	st->key = bt.key;
	st->keys = bt.key_events;
	st->lines = bt.lines;
	st->errors = bt.errors;
	st->links = (uint8_t)(bt.links + (bt.data_link ? 1u : 0u));
	st->offs = offs;
}

// The diagnostics line (diag_d878uvii.c)
static const char *const state_names[] = { "probe", "cut", "boot", "none", "setup", "on", "off", "wake" };

void d878uvii_bt_diag(d878uvii_bt_diag_t *d)
{
	d->state = ses.state < sizeof(state_names) / sizeof(state_names[0]) ? state_names[ses.state] : "?";
	d->module = bt.module_ver;
	d->board = bt.board_ver;
	d->aprs = bt.aprs_frames;
	d->aprs_bad = bt.aprs_bad;
	d->restarts = ses.restarted;
}

// The radio powers the module off for a P25 or NXDN transmission (radio_d878uvii.c, tx) only while it serves no link:
// with one up, the key fob or hand mic holding PTT would drop and end the transmission. A module the user turned off
// or one not set up serves none. Single byte reads, no lock
bool d878uvii_bt_linked(void)
{
	return bt_at_session_on(&ses) && bt_at_linked(&bt);
}

// From tx(), before the supply goes off: the session hears of the restart once tx_off has restored it
void d878uvii_bt_off(void)
{
	offs++;
	cut = true;
}

// The radio's last step, the supply about to fall: the module's rail down. Plain pin writes, because this runs where
// the scheduler no longer does (power_d878uvii.c's latch(false) never returns), so the session can't do it
void d878uvii_bt_power_off(void)
{
	bt_supply(false);
	supply = 0;
	want_on = false;
}

// The debug link's `board` section (docs/spec/debuglink.md 3.7, keys in docs/spec/hardware-d878uvii.md 10): what the
// module says. The last lines are the ones to read when the set-up does not get where it should - the module answers
// in its own words and nothing else on the radio can show them
#if CONFIG_DEBUGLINK
bool d878uvii_bt_view_line(uint8_t i, char *buf, uint8_t len)
{
	char last[5][BT_AT_TRACE_BYTES];

	NVIC_DisableIRQ(MCU_UART4_IRQn);
	bool have[5];
	for (uint8_t k = 0; k < 5u; k++) {
		have[k] = bt_at_trace(&bt, k, last[k], sizeof(last[k]));
	}
	const char *state = ses.state < sizeof(state_names) / sizeof(state_names[0]) ? state_names[ses.state] : "?";
	uint32_t lines = bt.lines, errors = bt.errors, keys = bt.key_events;
	uint32_t frames = bt.aprs_frames, bad = bt.aprs_bad;
	uint8_t links = (uint8_t)(bt.links + (bt.data_link ? 1u : 0u));
	int8_t aghf = bt_at_aghf(&bt);
	bool present = bt.present;
	char module[BT_AT_MODULE_VER];
	bt_at_clean(bt.module_ver, module, sizeof(module));
	char board_ver[BT_AT_BOARD_VER];
	bt_at_clean(bt.board_ver, board_ver, sizeof(board_ver));
	NVIC_EnableIRQ(MCU_UART4_IRQn);

	switch (i) {
	case 0:
		dl_fmt(buf, len, "bt.state=%s present=%u want=%s", state, present ? 1u : 0u, want_on ? "on" : "off");
		return true;
	case 1:
		dl_fmt(buf, len, "bt.module=%s", module);
		return true;
	case 2:
		dl_fmt(buf, len, "bt.board=%s aprs=%lu/%lu", board_ver, (unsigned long)frames, (unsigned long)bad);
		return true;
	case 3:
		dl_fmt(buf, len, "bt.aghf=%d links=%u", (int)aghf, links);
		return true;
	case 4:
		dl_fmt(buf, len, "bt.lines=%lu errors=%lu keys=%lu restarts=%u", (unsigned long)lines, (unsigned long)errors,
		       (unsigned long)keys, ses.restarted ? 1u : 0u);
		return true;
	case 5:
		dl_fmt(buf, len, "bt.last=%s", have[0] ? last[0] : "-");
		return true;
	case 6:
		dl_fmt(buf, len, "bt.last1=%s", have[1] ? last[1] : "-");
		return true;
	case 7:
		dl_fmt(buf, len, "bt.last2=%s", have[2] ? last[2] : "-");
		return true;
	case 8:
		dl_fmt(buf, len, "bt.last3=%s", have[3] ? last[3] : "-");
		return true;
	case 9:
		dl_fmt(buf, len, "bt.last4=%s", have[4] ? last[4] : "-");
		return true;
	default:
		return false;
	}
}
#endif	// CONFIG_DEBUGLINK

#endif
