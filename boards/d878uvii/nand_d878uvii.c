// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-d878uvii SPI NAND: Kioxia TC58CVG1S3HRAIG-class (2 Gbit) or a GigaDevice part (manufacturer 0x98 or 0xC8), on GPIO
// pins, bit-banged. The factory calibration is read from it; with CONFIG_NAND_STORAGE
// the core's storage lives in RadioFoundry's own block range (6.3, flash_d878uvii.c), the only blocks the driver will
// program or erase. One recursive mutex serializes every NAND transaction once the scheduler runs: the storage layer
// holds it across a whole read-modify-program sequence, which uses the chip's page buffer.
#include "d878uvii.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "flash/spi_nand/spi_nand.h"
#include "hal_time.h"
#include "app/watchdog.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

static void chip_select(bool active)
{
	mcu_pin_write(PIN_NAND_CS, !active);
}

// Mode 0, MSB first: data out while the clock is low, sampled on the rising edge. Each half period is a GPIO store at
// 120 MHz, but a store is not a wait: the chip needs its 7.5 ns and the flash its own read delay before MISO means
// anything, so a few NOPs hold the edge
static inline void settle(void)
{
	__asm volatile("nop\n\tnop\n\tnop\n\tnop");
}

static uint8_t xfer_byte(uint8_t out)
{
	uint8_t in = 0;
	for (uint8_t m = 0x80; m != 0; m >>= 1) {
		mcu_pin_write(PIN_NAND_MOSI, (out & m) != 0);
		mcu_pin_write(PIN_NAND_CLK, true);
		settle();
		if (mcu_pin_read(PIN_NAND_MISO)) {
			in |= m;
		}
		mcu_pin_write(PIN_NAND_CLK, false);
		settle();
	}
	return in;
}

static bool xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		uint8_t v = xfer_byte(tx != NULL ? tx[i] : 0xFF);
		if (rx != NULL) {
			rx[i] = v;
		}
	}
	return true;
}

static const spi_bus_t bus = { .select = chip_select, .xfer = xfer };
// 2 KB pages with 64 spare bytes (on-die ECC on, its default), 64 pages per block. The block count is what the chip
// states about itself (d878uvii_nand_init): the 2048 below is the 2 Gbit part this board was brought up on
static spi_nand_t nand = {
	.bus = &bus,
	.page_size = 2048,
	.spare_size = 64,
	.pages_per_block = 64,
	.blocks = 2048,
#if CONFIG_NAND_STORAGE
	// Feature 0xB0: ECC on (both parts' default), Kioxia's high speed read off
	// (the internal data move needs it off). Every block locked (0xA0 = 0x38) except during a program or erase.
	// Writes only in RadioFoundry's ranges: the ID database's, and the sectors' right after it
	.config = 0x10,
	.lock_all = 0x38,
	.write_first = D878UVII_NAND_IDDB_FIRST,
	.write_blocks = D878UVII_NAND_IDDB_BLOCKS + D878UVII_NAND_RFOUNDRY_BLOCKS,
#endif
};
#if CONFIG_NAND_STORAGE
_Static_assert(D878UVII_NAND_IDDB_FIRST + D878UVII_NAND_IDDB_BLOCKS == D878UVII_NAND_RFOUNDRY_FIRST,
	       "the write window is one run of blocks: the ID database's range right below the sectors'");
#endif
static bool ready;
static SemaphoreHandle_t lock;

// Blocks the chip states about itself, or those of the 2 Gbit part the radio mounts when its parameter page says
// nothing: the two device codes that answer there are the 2 Gbit parts
#define MFR_KIOXIA	0x98u
#define DEVICE_2GBIT_A	0xCBu
#define DEVICE_2GBIT_B	0xEBu
#define BLOCKS_2GBIT	2048u

static uint16_t chip_blocks(void)
{
	spi_nand_geometry_t g;
	if (spi_nand_read_geometry(&nand, &g)) {
		return (uint16_t)g.blocks;
	}
	return nand.manufacturer == MFR_KIOXIA && (nand.device == DEVICE_2GBIT_A || nand.device == DEVICE_2GBIT_B) ?
		BLOCKS_2GBIT : 0u;
}

void d878uvii_nand_lock(void)
{
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTakeRecursive(lock, portMAX_DELAY);
	}
}

void d878uvii_nand_unlock(void)
{
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGiveRecursive(lock);
	}
}

#if CONFIG_NAND_STORAGE
// RadioFoundry's ranges as the layers see them (nand_dev_t): blocks and pages from the range's first block, the range
// in ctx. The driver's write window refuses anything outside both as well. Where they start is decided at start-up
// (d878uvii_nand_init): at the top of whatever chip is fitted
typedef struct {
	uint16_t first, blocks;
} range_t;

static range_t sectors_range = { D878UVII_NAND_RFOUNDRY_FIRST, D878UVII_NAND_RFOUNDRY_BLOCKS };
static range_t iddb_range = { D878UVII_NAND_IDDB_FIRST, D878UVII_NAND_IDDB_BLOCKS };
#endif

bool d878uvii_nand_init(void)
{
	if (lock == NULL) {
		lock = xSemaphoreCreateRecursiveMutex();
	}
	mcu_pin_out(PIN_NAND_CS, true, false);
	mcu_pin_out(PIN_NAND_CLK, false, false);
	mcu_pin_out(PIN_NAND_MOSI, false, false);
	mcu_pin_in(PIN_NAND_MISO, MCU_PULL_UP);
	d878uvii_nand_lock();
	ready = spi_nand_probe(&nand);
	if (ready) {
		uint16_t blocks = chip_blocks();
		// Nothing says how big the chip is: refuse to read or write rather than run off the end of it or into the
		// blocks above it, which on a smaller part hold whatever the radio's own firmware put there
		nand.blocks = blocks;
#if CONFIG_NAND_STORAGE
		if (blocks >= D878UVII_NAND_IDDB_BLOCKS + D878UVII_NAND_RFOUNDRY_BLOCKS) {
			// The same two ranges at the top of this chip: the sectors' 32 blocks, and the ID database's 224 below
			// them, so a 1 Gbit part keeps them inside its own array
			sectors_range.first = (uint16_t)(blocks - D878UVII_NAND_RFOUNDRY_BLOCKS);
			iddb_range.first = (uint16_t)(blocks - D878UVII_NAND_RFOUNDRY_BLOCKS - D878UVII_NAND_IDDB_BLOCKS);
			nand.write_first = iddb_range.first;
			nand.write_blocks = D878UVII_NAND_IDDB_BLOCKS + D878UVII_NAND_RFOUNDRY_BLOCKS;
		} else {
			sectors_range.blocks = 0;
			iddb_range.blocks = 0;
			nand.write_first = 0;
			nand.write_blocks = 0;
		}
#endif
	}
	d878uvii_nand_unlock();
	return ready;
}

uint16_t d878uvii_nand_blocks(void)
{
	return (uint16_t)(ready ? nand.blocks : 0);
}

bool d878uvii_nand_ready(void)
{
	return ready;
}

uint16_t d878uvii_nand_id(void)
{
	return (uint16_t)(nand.manufacturer << 8 | nand.device);
}

bool d878uvii_nand_read(uint32_t addr, void *buf, uint32_t len)
{
	d878uvii_nand_lock();
	bool ok = ready && spi_nand_read(&nand, addr, buf, len);
	d878uvii_nand_unlock();
	return ok;
}

bool d878uvii_nand_read_any(uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed)
{
	d878uvii_nand_lock();
	bool ok = ready && spi_nand_read_any(&nand, addr, buf, len, ecc_failed);
	d878uvii_nand_unlock();
	return ok;
}

#if CONFIG_NAND_STORAGE
#define PPB		64u
#define MAX_CHUNKS	2u

static uint32_t pages(const range_t *r)
{
	return (uint32_t)r->blocks * PPB;
}

static uint32_t first_page(const range_t *r)
{
	return (uint32_t)r->first * PPB;
}

static bool dev_read(void *ctx, uint32_t page, uint16_t column, void *buf, uint32_t len)
{
	const range_t *r = ctx;
	d878uvii_nand_lock();
	bool ok = ready && page < pages(r) && spi_nand_read_page(&nand, first_page(r) + page, column, buf, len);
	d878uvii_nand_unlock();
	return ok;
}

static nand_result_t result(spi_nand_result_t r)
{
	return r == SPI_NAND_DONE ? NAND_OK : r == SPI_NAND_FAILED ? NAND_FAILED : NAND_ERROR;
}

static nand_result_t dev_program(void *ctx, uint32_t page, uint32_t src, const nand_chunk_t *chunks, unsigned n)
{
	const range_t *rg = ctx;
	spi_nand_chunk_t c[MAX_CHUNKS];
	if (!ready || page >= pages(rg) || (src != NAND_SECTORS_NO_PAGE && src >= pages(rg)) || n > MAX_CHUNKS) {
		return NAND_ERROR;
	}
	for (unsigned i = 0; i < n; i++) {
		c[i].column = chunks[i].column;
		c[i].len = chunks[i].len;
		c[i].data = chunks[i].data;
	}
	d878uvii_nand_lock();
	spi_nand_result_t r = spi_nand_program(&nand, first_page(rg) + page,
					       src == NAND_SECTORS_NO_PAGE ? SPI_NAND_NO_PAGE : first_page(rg) + src, c, n);
	d878uvii_nand_unlock();
	return result(r);
}

static nand_result_t dev_erase(void *ctx, uint16_t block)
{
	const range_t *rg = ctx;
	if (!ready || block >= rg->blocks) {
		return NAND_ERROR;
	}
	d878uvii_nand_lock();
	spi_nand_result_t r = spi_nand_erase(&nand, rg->first + block);
	d878uvii_nand_unlock();
	return result(r);
}

static bool dev_block_bad(void *ctx, uint16_t block, bool *bad)
{
	const range_t *rg = ctx;
	d878uvii_nand_lock();
	bool ok = ready && block < rg->blocks && spi_nand_block_bad(&nand, rg->first + block, bad);
	d878uvii_nand_unlock();
	return ok;
}

static void dev_mark_bad(void *ctx, uint16_t block)
{
	const range_t *rg = ctx;
	if (ready && block < rg->blocks) {
		d878uvii_nand_lock();
		spi_nand_mark_bad(&nand, rg->first + block);
		d878uvii_nand_unlock();
	}
}

// The sector layer's long loops keep the CPU with busy waits: the watchdog is fed per block or sector, and every
// DEV_BUSY_YIELD_MS of such work gives the other tasks one tick (docs/spec/watchdog.md 4)
#define DEV_BUSY_YIELD_MS	20u

static void dev_busy(void *ctx)
{
	static uint32_t last_yield;
	(void)ctx;
	uint32_t now = hal_millis();
#if CONFIG_WATCHDOG
	watchdog_kick(now);
#endif
	if (now - last_yield >= DEV_BUSY_YIELD_MS && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		vTaskDelay(1);
		last_yield = hal_millis();
	}
}

// The factory's block test leaves ten 0x55 bytes at the start of each block, the rest erased (read on a radio, in
// RadioFoundry's range too): blank to the sector layer
static const uint8_t factory_mark[10] = { 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 };

const nand_dev_t d878uvii_nand_dev = {
	.ctx = (void *)&sectors_range,
	.pages_per_block = PPB,
	.blocks = D878UVII_NAND_RFOUNDRY_BLOCKS,
	.spare_size = 64,
	.read = dev_read,
	.program = dev_program,
	.erase = dev_erase,
	.block_bad = dev_block_bad,
	.mark_bad = dev_mark_bad,
	.busy = dev_busy,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
};

const nand_dev_t d878uvii_nand_iddb_dev = {
	.ctx = (void *)&iddb_range,
	.pages_per_block = PPB,
	.blocks = D878UVII_NAND_IDDB_BLOCKS,
	.spare_size = 64,
	.read = dev_read,
	.program = dev_program,
	.erase = dev_erase,
	.block_bad = dev_block_bad,
	.mark_bad = dev_mark_bad,
	.busy = dev_busy,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
};

#endif
