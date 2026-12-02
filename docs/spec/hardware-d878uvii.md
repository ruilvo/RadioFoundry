<!-- SPDX-License-Identifier: MIT -->
# AnyTone AT-D878UVII Plus hardware

A handheld of the [Anytone family](hardware-anytone.md): a GD32F303 driving an SCT3258 DMR baseband, with an AT1846S
as the transceiver. This page is the board's own wiring and calibration; the family's shared parts (the baseband's
boot, the codec inside it, the update mode) are on the family page.

Board `d878uvii` is the **Plus**: the radio with the Bluetooth and APRS daughterboard. The AT-D878UVII without the
Plus has no daughterboard, and the AT-D878UV and AT-D868UV are other radios; neither runs this image. Its `[status]`
and the open items are in [radios.md](radios.md).

Nothing on this page has been measured on a radio yet: the board builds and its host tests pass, and every value here
comes from what the vendor firmware configures and from the chip datasheets. A value marked `(datasheet)` is from the
SCT3258 or AT1846S datasheet; unmarked values are the vendor firmware's own settings and wiring, which the radio
follows, and are not yet confirmed by a measurement of ours.

## 1. What is in it

| Item | Part |
|---|---|
| MCU | GD32F303VGT6, 1 MB program flash, 96 KB RAM, 12 MHz crystal |
| DMR baseband | Sicomm SCT3258 over an 8-bit parallel host port; runs DMR layers 1-2 and the AMBE+2 vocoder |
| Audio codec | TLV320AIC3204, on the baseband's I2S and its own I2C master; the MCU never touches it |
| Transceiver | AT1846S on a bit-banged 3-wire bus, 26 MHz reference from the MCU's DAC1 trim |
| PA | two AFT05MS006, keyed by the MCU's gates and driven by DAC0 |
| Audio amplifier | HM8872, switched by **PA7** |
| External flash | 2 Gbit SPI NAND, Kioxia TC58CVG1S3HRAIG (ID `98 CB`); bit-banged |
| FM broadcast | RDA5802N on a software I2C at 0x10 |
| GPS | ATGM336H or T3RV1, USART1 at 9600 baud, powered from the AT1846S's GPIO2 |
| Bluetooth and APRS | a daughterboard on UART3 at 115200 baud, with its own firmware; **Plus only** |
| Display | 1.77" 160x128 color TFT, ST7735S class, 8-bit 8080 bus |
| Keys | 3x8 matrix, four direct keys, a quadrature knob, a volume potentiometer |
| Accelerometer | an MMA8653FC at I2C 0x1D may be fitted; the board does not use it |

Bands: 136-174 MHz and 400-480 MHz transmit, 400-520 MHz receive. There is no air band, no 220 MHz band and no
second receiver.

## 2. SoC and boot

| Item | Value |
|---|---|
| Clock | 12 MHz crystal, 120 MHz core |
| Application | program flash 0x08004000 up (the bootloader holds 0x08000000-0x08003FFF) |
| RAM | 0x20000000, 96 KB less 272 bytes kept ([memory.ld](../../boards/d878uvii/memory.ld)) |
| Baseband boot block | the last 4 KB of the 1 MB flash, `__codec_slot` 0x080FF000-0x08100000 |
| Watchdog | the vendor firmware services one of about 2500 ms; RadioFoundry uses [app/watchdog](../../core/app/watchdog.h) |
| Debug | SWD on PA13/PA14 and JTAG on PB3/PB4, all four of which this radio uses for keys and the RF bus, so the board turns the whole SWJ port off (`mcu_swd_release()`) after the clock starts. Recovery needs a connect-under-reset through the SWD pads |

The board drives every gate low in its first instructions: **PC4** (the PA's supply), **PE6** (its bias), **PA7** (the
amplifier), **PE0** (the audio route), **PA1** (the daughterboard's supply) and the baseband's PD1, PD7, PC7, PC12 and
PD2-PD6. The power hold **PC3** is the one line that goes high.

## 3. Pin map

Pins are `P<port><number>`; the port and bit macros are in [pins.h](../../boards/d878uvii/pins.h).

### 3.1 Display

| Signal | Pin | Note |
|---|---|---|
| Data 0-7 | PE7-PE14 | bit 0 on PE7; the keypad matrix drives the same pins |
| Write | PB13 | low strobe per byte |
| Data/command | PB10 | low = command |
| Chip select | PB12 | low = selected |
| Reset | PB11 | also a panel-variant strap: read at 2 ms and 50 ms after reset, then an output |
| Read | PE15 | held high; the display is never read |

### 3.2 Keypad and knobs

| Signal | Pin | Note |
|---|---|---|
| Rows 0-7 | PE7-PE14 | driven low one at a time, low = row selected |
| Column 0 | PC5 | pull-up, low = key closed |
| Column 1 | PB1 | pull-up |
| Column 2 / **PF3** | PB2 | the same line: **PF3** is read with every row high, and then column 2 is skipped |
| PTT | PA10 | pull-up, low = pressed |
| PF1 | PE1 | pull-up |
| PF2 | PA14 | pull-up; this is the SWD clock |
| Encoder A / B | PC8 / PC9 | both edges of A interrupt, one count per detent |
| Volume | PC2 | ADC channel 12, a potentiometer: 0-100 % over 1741-3163 counts |

The matrix settles 5 µs after a row goes low. Pressing **PF3** shorts column 2 to ground, so a scan that reads the
matrix while it is down would see a key on rows 0 and 1; the scan reads **PF3** first and skips column 2 while it is
down.

| Row | Column 0 (PC5) | Column 1 (PB1) | Column 2 (PB2) |
|---|---|---|---|
| 0 | **1** | **MENU** | **P1** |
| 1 | **2** | **Up** | **P2** |
| 2 | **3** | **Down** |  |
| 3 | **4** | **7** |  |
| 4 | **5** | **8** |  |
| 5 | **6** | **9** |  |
| 6 | **0** | **#** |  |
| 7 | **\*** | **EXIT** |  |

### 3.3 Flash, RF and baseband

| Signal | Pin | Note |
|---|---|---|
| NAND chip select | PB8 | low = selected |
| NAND clock | PB14 | mode 0, 1 µs per half clock |
| NAND data in | PB15 | the NAND's IO0, output from the MCU |
| NAND data out | PA15 | the NAND's IO1; both are inputs during a dual read |
| RF bus clock | PB3 | AT1846S SCLK |
| RF bus data | PB4 | AT1846S SDIO, bidirectional |
| RF bus select | PB5 | AT1846S SEN, low = selected |
| Baseband data 0-7 | PD8-PD15 | 8-bit host port |
| Baseband CS / WR / RD | PD2 / PD3 / PD4 | Intel mode, all active low |
| Baseband HOBI | PD5 | input, low = the baseband has a word for the MCU |
| Baseband reset | PD6 | low = reset |
| Baseband wake / restart / sleep | PD1 / PD7 / PC7 | low = inactive |
| Baseband enables | PA8 then PC6 | both high before the reset is released |
| Baseband strap | PC12 | PIO1, held low at reset and then released to its pull-down |
| PA supply / bias | PC4 / PE6 | keyed in that order, 4 µs apart |
| PA drive | PA4 | DAC0, 12 bits |
| Reference trim | PA5 | DAC1, the 26 MHz TCXO's pull |
| Receive tuning | PA6 | TIMER2 channel 0, a 12-bit PWM into the front end |
| DMR slot line | PD0 | input, interrupts on both edges; high while the baseband's slot is on air |
| Tone | PB9 | TIMER3 channel 3, analog (floating) while idle |

### 3.4 Power, audio, LEDs and the rest

| Signal | Pin | Note |
|---|---|---|
| Power hold | PC3 | high keeps the radio on |
| Power knob | PA0 | input pull-up, high = the volume knob is at its off detent |
| Speaker amplifier | PA7 | high = on |
| Audio route | PE0 | high = the baseband's codec to the amplifier |
| Battery | PC1 | ADC channel 11, a 4:1 divider: 4095 counts = 13.2 V |
| LED green / blue / red | PE3 / PE4 / PE5 | high = on |
| Backlight | PB0 | TIMER7 channel 1, complementary output |
| USB pull-up | PE2 | high connects the D+ pull-up |
| USB D- / D+ | PA11 / PA12 | full speed, CDC, 28E9:018A |
| I2C clock / data | PB6 / PB7 | software I2C: the RDA5802N at 0x10, an accelerometer at 0x1D |
| Accelerometer interrupt | PA9 | rising edge |
| GPS TX / RX | PA2 / PA3 | USART1, 9600 8N1 |
| Bluetooth TX / RX | PC10 / PC11 | UART3, 115200 8N1 |
| Daughterboard supply | PA1 | high = on |

## 4. Display

An ST7735S-class controller behind an 8-bit 8080 bus, 160x128 addressed. The board's `st7735_bus_t` writes a byte,
strobes **PB13** low three times and high twice, and the driver sends the high byte first. `MADCTL` is 0x88 (MY | BGR),
so the controller walks the 128-line axis on the column-address register `0x2A` and the 160-line one on the row-address
register `0x2B`: the frame buffer's y is the panel's column and its x the panel's row, and a window's pixels run down a
column. The driver's `transpose` flag is set for it.

The vendor init is `SLPOUT` + 120 ms, `B1`/`B2`/`B3` = 01 01 01, `B4` = 03, `C0` = 28 08 84, `C1` = C0, `C2` = 0C 00,
`C3` = 8C 2A, `C4` = 8A EE, `C5` = 0C, `MADCTL` 0x88, the `E0`/`E1` gamma pair, `COLMOD` = 0x55, then a window of
0x2A end 0x80 and 0x2B end 0xA0. That sequence is the board's own `st7735_t.init` table: the driver's built-in tables
are for other panels and send `COLMOD` 0x05, which this controller reads as a different pixel format and renders as
garbage. The board turns the display on with `0x29` after clearing it.

**Panel variants.** Two panel builds exist. PB11 reads a strap before it becomes the reset output, and that decides
the backlight curve: the vendor keeps six levels per variant, `{0, 40, 120, 400, 1300, 4095}` and
`{0, 2600, 2950, 3300, 3700, 4095}`. The second panel only lights above about 60 %, so the board picks the table from
the strap. Which strap value is which panel is not confirmed.

**Backlight.** PB0 is TIMER7 channel 1 as a complementary output: prescaler 3, period 4095 (about 7.3 kHz), and the
compare register is written inverted (`period + 1 - duty`) because the pin is the channel's complement.

## 5. External flash

A 2 Gbit SPI NAND on a bit-banged bus, page 2048 bytes, block 128 KiB (256 MiB in 2048 blocks). The vendor firmware
accepts Toshiba (`98`) and GigaDevice (`C8`) parts; this one answers `98 CB`. It needs the standard NAND command set:
`9F` ID, `0F`/`C0` status, `13` page load, `3B` dual cache read, `02` program load, `10` program execute, `06` write
enable, `D8` block erase.

The layout RadioFoundry uses, in blocks:

| Range | Blocks | Owner |
|---|---|---|
| 0-1183 | 1184 | the codeplug and the vendor firmware's settings records (0x02501000 and 0x02521000) |
| 1184-1515 | 332 | the vendor firmware's data (do not assume it is free) |
| 1516-1723 | 208 | factory calibration at 0x02F60000 and its copy at 0x02F80000: never written, never erased |
| 1792-2015 | 224 | the codeplug database ([nand_sectors](../../drivers/flash/nand_sectors), [nand_blocks](../../drivers/flash/nand_blocks)), block 192 logical |
| 2016-2047 | 32 | RadioFoundry's own storage |

`flash_d878uvii.c` maps the last two ranges and reports no calibration region at all, so nothing above the flash
service can reach the factory data. A write to the calibration blocks is the one mistake this radio does not recover
from without a bench.

## 6. Factory calibration

Two copies of one 128 KiB block, 0x02F60000 and 0x02F80000, of which 0x620 bytes are used. A copy is valid when its
last eight bytes end `55 55 AA AA` and do not start `AA AA 55 55`; the board reads A and falls back to B. The vendor
first-run marker `'w' 'w'` sits at 0x14.

| Offset | Size | What |
|---|---|---|
| 0x000 / 0x020 | 32 + 32 | UHF and VHF band blocks: 12-bit reference trim at +0 (UHF), the four power bases at +2..+5 (low, mid, high, turbo), deviation at +6..+8, the squelch base at +9, three front-end tune points at +10, +12 and +14 |
| 0x040 | 10 | analog-mode gains: transmit before and after the limiter, CTCSS, DCS, receive volume |
| 0x080 / 0x0C0 | 39 + 39 | the baseband's UHF and VHF blocks: converter offsets, last-word bases at +10/+12 (+14), the demodulator gain, and the codec's trims |
| 0x100 | 4 words | slot timing, with an `'f'` marker; without it the first two bytes are 0x00 0x6E |
| 0x200 | 4 x 128 | power flatness, one byte per MHz from 400 MHz, per level; index 60 (460 MHz) is the reference |
| 0x400 | 4 x 64 | the same from 136 MHz; index 19 (155 MHz) is the reference |
| 0x500 / 0x520 | 20 / 25 | squelch flatness, 2 MHz steps (VHF) and 5 MHz steps (UHF) |

`boards/d878uvii/rf_plan.c` turns that into the numbers the radio uses, and the host test in
`boards/d878uvii/tests/` covers each:

- **Transmit power.** `value = block[2 + level] + flatness[index] - flatness[reference]`, clamped to 0-255 and shifted
  left by 4 to the 12-bit DAC. Index is `f/1 MHz - 400` for UHF and `f/1 MHz - 136` for VHF.
- **Receive tuning.** Three points at block +10, +12 and +14, interpolated, doubled at the top of the band, clamped
  to 0xFFF.
- **Squelch.** The band's base minus 2 per level, plus the flatness reference minus the segment's entry.
- **Reference trim.** The UHF block's 12-bit trim, to DAC1.

## 7. Transceiver

The AT1846S takes an 8-bit address (bit 7 set to read) then 16 data bits, MSB first, on SEN/SCLK/SDIO.

The board writes the reference-oscillator start-up table (26 MHz: register 0x04 = 0x0FD0 among others), runs the
chip's own calibration (0x30 = 0x4006, then 0x27 = 74A4, 7CA4, 6CA4), sets the page-1 AGC table, and then per mode:

| Register | Receive | Transmit |
|---|---|---|
| 0x0A | 4380 (narrow) / 43A0 (wide) / 4381 (digital) | 3BA0 / 3BA0 / 3BA1 |
| 0x41 | - | 070F, microphone gain |
| 0x44 | 09F9 | 09FF / 09FF / 0BFF |
| 0x58 | 8085 / 8085 / 80E5 | 8405 / 8405 / 80E5 |
| 0x40 | 0030 | 0030 |

Two chip revisions exist. The N version needs register 0x0F = 0x8C24 and 0x13 = 0xB100 where the S version has
0xA100; a `1846N` string in a calibration page picks it. The board does not choose between them yet.

The chip's own GPIO pins switch the RF board, and the MCU has no other control over them: GPIO3 mutes the
microphone, GPIO0 and GPIO4 enable the receive front end above and below 300 MHz, GPIO5 selects the transmit path
above 300 MHz, GPIO7 the 165-300 MHz transmit filter, and **GPIO2 powers the GPS**. The board's `d878uvii_gps_power()`
is empty until those writes are added.

**Keying.** PE6, then PC4, then 4 µs, then DAC0. Unkeying is the reverse: DAC0 to 0, 4 µs, then both gates off. Low
and mid power write the DAC straight. High and turbo shape it with a 64-step raised-cosine: delay 180 µs, rise
2300 µs, hold 270 µs, fall 1000 µs, scaled to the level's DAC value. The slot line PD0 starts and stops the ramp for
a DMR burst, which is what `sct_pa_gate.h` sequences on top.

## 8. Audio

The MCU is not in the audio path: the baseband's codec feeds the amplifier through I2S, and the SCT3258 configures the
TLV320AIC3204 over its own I2C. The board has two switches, **PA7** (the amplifier's enable, high = on) and **PE0**
(the route, high = the codec's output), and nothing else. That is why the board sets `CAP_NO_PCM` and `BOARD_NO_PCM`:
there is no sample stream for the MCU to read or write, so the microphone level for VOX is unavailable and VOX is not
written.

Battery: channel 11 through a 4:1 divider, 4095 counts = 13.2 V, with an offset byte in the settings records
(`(byte - 100) * 10` mV, 100 = none). The board's low and critical thresholds are 6.85 V and 6.45 V for the 7.4 V pack.

## 9. Baseband

The family page has the host port, the boot block and its hash ([hardware-anytone.md](hardware-anytone.md) 6). This
board's own lines are PD1 (wake), PD7 (restart), PC7 (sleep) and the reset sequence: both enables high, PC12 and
PIO1 low, 200 ms off, then reset high for 100 ms, low for 500 ms, high, and PIO1 released to its pull-down input.
`modem_d878uvii.c` runs it and loads the block from the image's `__codec_slot`.

## 10. GPS, Bluetooth and the FM tuner

- **GPS**: USART1, 9600 baud, NMEA. The module's supply is the AT1846S's GPIO2, so it is only on while that is set.
- **Bluetooth and APRS (Plus)**: UART3 at 115200 baud to the daughterboard, which runs its own firmware and answers
  AT commands. It holds the APRS receiver and modem too, so on this radio APRS is a KISS stream from the daughterboard
  and not the MCU's AFSK. The Bluetooth link is not written yet; `CAP_BT_PTT`'s key source and the APRS receive path
  are open.
- **FM broadcast**: RDA5802N on the software I2C at 0x10, its audio into the same amplifier. No AM.

## 11. Update mode and recovery

The vendor bootloader at 0x08000000-0x08003FFF has a USB CDC update mode (28E9:018A) that takes a plain image at
0x08004000, 32 bytes at a time, with a checksum per frame, and answers 921600 baud. That protocol is what
[tools/anytone_update.py](../../tools/anytone_update.py) speaks, so no new loader is needed for this radio.

To enter it: connect the cable with the radio off, hold **PTT** and the **top key**, then switch the radio on; the red
LED blinks and the update screen shows. The vendor firmware's own description names that key the green one, but the
bootloader reads PA10 and PB2, which is PTT and the top key; the board's key map and the update tool assume those two.

The update mode answers the model name **D878UV2** (seven bytes, then the hardware and version bytes), which is also
what the radio's version text carries. Only that name installs this board's image.

## 12. Open items

- The board boots RadioFoundry, enumerates on USB and draws its screen. Still to check on a radio: the panel strap's
  meaning and the backlight curve, then the key matrix.
- The AT1846S N/S revision choice, the per-band transmit filters (GPIO5, GPIO7) and the receive front-end switches
  (GPIO0, GPIO4) are not driven yet: the chip's tuning table covers the frequency but not the RF board's routing.
- The shaped ramp (high and turbo) has the vendor's timings but has not been checked keyed; the DMR gate timings in
  `sct_pa_gate.h` were measured on another radio of the family.
- GPS power through the AT1846S's GPIO2, and the daughterboard's Bluetooth/APRS paths, are not written.
- VOX and the FM transmit tones are not written (no MCU microphone level, and the transmit-tone registers are
  unconfirmed).
