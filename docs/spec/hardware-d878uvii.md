<!-- SPDX-License-Identifier: MIT -->
# AnyTone AT-D878UVII Plus hardware

A handheld of the [Anytone family](hardware-anytone.md): a GD32F303 driving an SCT3258 DMR baseband, with an AT1846S
as the transceiver. This page is the board's own wiring and calibration; the family's shared parts (the baseband's
boot, the codec inside it, the update mode) are on the family page.

Board `d878uvii` is the **Plus**: the radio with the Bluetooth and APRS daughterboard. The AT-D878UVII without the
Plus has no daughterboard, and the AT-D878UV and AT-D868UV are other radios; neither runs this image. Its `[status]`
and the open items are in [radios.md](radios.md).

What has been seen on a radio: the board boots, enumerates on USB as 28E9:018A, draws its screen, and the key matrix
map below comes from a capture on the radio. Everything else is what the vendor firmware (4.00) configures and what the
chip datasheets say. A value marked `(datasheet)` is from the SCT3258, AT1846S, GD32F303, Kioxia or HM8872 datasheet;
unmarked values are the vendor firmware's own settings and wiring, which this board follows, and are not yet confirmed
by a measurement of ours. A value marked *not confirmed* has no source beyond an inference.

## 1. What is in it

| Item | Part |
|---|---|
| MCU | GD32F303VGT6, Cortex-M4F, LQFP100, 1 MB program flash, 96 KB SRAM, 12 MHz crystal |
| DMR baseband | Sicomm SCT3258 (CML Microcircuits SCT3258TD), QFN64, 12.288 MHz input, over an 8-bit parallel host port; runs DMR layers 1-2 and the AMBE+2 vocoder |
| Audio codec | TI TLV320AIC3204, I2C address 0x18, on the baseband's I2S and its own I2C master (the baseband's PIO0/PIO1); the MCU never touches it |
| Transceiver | AT1846S on a bit-banged 3-wire bus, 26 MHz reference from the MCU's DAC1 trim |
| PA | two AFT05MS006, keyed by the MCU's gates and driven by DAC0; rated 7 W VHF and 6 W UHF |
| Audio amplifier | HM8872, 8 W class-AB/D selectable, switched by **PA7** |
| External flash | 2 Gbit SPI NAND, Kioxia TC58CVG1S3HRAIG (ID `98 CB`); bit-banged, dual-I/O reads |
| FM broadcast | RDA5802N on a software I2C at 0x10, 32.768 kHz crystal, 50 us de-emphasis |
| GPS | ATGM336H or T3RV1, USART1 at 9600 baud, NMEA; powered from the AT1846S's GPIO2 |
| Bluetooth and APRS | a daughterboard on UART3 at 115200 baud, with its own firmware; **Plus only** |
| Display | 1.77" 160x128 color TFT, ST7735S class, 8-bit 8080 bus |
| Keys | 3x8 matrix, four direct keys, a quadrature knob, a volume potentiometer |
| Accelerometer | an MMA8653FC at I2C 0x1D (WHO_AM_I 0x5A) may be fitted; the vendor firmware uses it for man-down |
| RTC | the GD32F303's own RTC on a 32768 Hz crystal; whether the crystal and a backup cell are fitted is *not confirmed* |

Bands: 136-174 MHz and 400-480 MHz transmit, 400-520 MHz receive. There is no air band, no 220 MHz band and no
second receiver.

The Plus daughterboard is its own computer, not a chip on the MCU's buses:

| Item | Part |
|---|---|
| Board MCU | Huada HC32F005C6, Cortex-M0+, 32 KB flash, 4 KB RAM, 32 MHz |
| Modem | CML Microcircuits CMX865A (V.22bis / Bell 202A / V.23, DTMF), 6.144 MHz crystal |
| Bluetooth sub-module | a separate board: a BT SoC, a Nuvoton NAU88C22YG audio codec and a serial EEPROM for pairing and config |
| Audio/data routing | a CALMPF analog switch between the modem and the Bluetooth module |
| Links | UART0 to the Bluetooth module (P3.5/P3.6), UART1 to the radio (P0.1/P0.2), modem reset P3.3 (active low, 300 ms) |

Two daughterboard builds exist and are not interchangeable: one drives the modem as a software bit stream (TX on P1.4,
RX on P0.3 with a GPIO interrupt), the other drives a CMX865A over its C-BUS (P1.4 CS, P1.5 SCLK, P2.4 CDATA, P2.3
RDATA, P0.3 IRQ). Which one a radio has is *not confirmed* from the radio side.

## 2. SoC and boot

| Item | Value |
|---|---|
| Clock | 12 MHz crystal (HXTAL), PLL multiplier 10, 120 MHz core, APB1 /2 (60 MHz), timer clock 120 MHz, flash wait states 2 |
| Application | program flash 0x08004000 up (the bootloader holds 0x08000000-0x08003FFF) |
| RAM | 0x20000000, 96 KB less 272 bytes kept ([memory.ld](../../boards/d878uvii/memory.ld)); the vendor's initial stack pointer is 0x20015858, about 10 KB below the top |
| Baseband boot block | the last 4 KB of the 1 MB flash, `__codec_slot` 0x080FF000-0x08100000 |
| Internal flash | two banks split at 0x08080000, 2 KiB pages; option bytes at 0x1FFFF800 (the vendor never writes them) |
| Watchdog | the free watchdog (FWDGT) at 0x40003000, keyed 0x5555 / 0xAAAA / 0xCCCC; the vendor arms it with (prescaler, reload) = (0, 100) at most sites and (1, 0) at two, and services one of about 2500 ms. The FWDGT runs from its own oscillator, whose frequency is not measured, so that figure is the vendor's service interval, not a timeout. RadioFoundry uses [app/watchdog](../../core/app/watchdog.h) |
| Interrupt priority grouping | 4 preemption bits (SCB AIRCR 0x300), so 16 preemption levels |
| Debug | SWD on PA13/PA14 and JTAG on PB3/PB4, all four of which this radio uses for keys and the RF bus, so the board turns the whole SWJ port off (`mcu_swd_release()`) after the clock starts. Recovery needs a connect-under-reset through the SWD pads |

The board drives every gate low in its first instructions: **PC4** (the PA's supply), **PE6** (its bias), **PA7** (the
amplifier), **PE0** (the audio route), **PA1** (the daughterboard's supply) and the baseband's PD1, PD7, PC7, PC12 and
PD2-PD6. The power hold **PC3** is the one line that goes high. The radio driver raises **PA7** again as it starts and
leaves it up while the radio is on (section 8).

The vendor firmware re-probes the key matrix before the scheduler starts and takes a different path per internal code:
code 0x0C enters the USB/frame-forward loop, 0x05 the Bluetooth data mode, and 0x0D, 0x0E and 0x02 three further modes
whose user-visible purpose is not established. Two further probes read lines directly, not through the matrix: PA10 with
PB2 (the update-mode combination, section 11), and PA13/PA14/PE1.

## 3. Pin map

Pins are `P<port><number>`; the port and bit macros are in [pins.h](../../boards/d878uvii/pins.h). The peripheral
blocks the vendor firmware uses are on the GD32F303's map: TIMER2 at 0x40000400, TIMER3 at 0x40000800, TIMER4 at
0x40000C00, TIMER5 at 0x40001000, TIMER6 at 0x40001400, TIMER7 at 0x40013400, ADC0 at 0x40012400, DAC at 0x40007400,
USART1 at 0x40004400, UART3 at 0x40004C00 and USB FS at 0x40005C00.

### 3.1 Display

| Signal | Pin | Note |
|---|---|---|
| Data 0-7 | PE7-PE14 | bit 0 on PE7; the keypad matrix drives the same pins |
| Write | PB13 | low strobe per byte; the panel latches on the rising edge |
| Data/command | PB10 | low = command |
| Chip select | PB12 | low = selected; high between bytes |
| Reset | PB11 | also a panel-variant strap: read at 2 ms and 50 ms after reset, then an output |
| Read | PE15 | held high by the board; the display is never read. Whether PE15 is the panel's RD line or a keypad input is *not confirmed*: the vendor configures only PE7-PE14 as the bus, and its one read-shaped helper has no caller |

The vendor's byte writer sets the data lines and control bits with separate port writes; the board writes all eight data
lines in one store and then pulses PB13 (low, low, low, high, high), which holds the low phase well above the panel's
15 ns minimum at 120 MHz and gives one clean rising edge. Either way PB10 is low for a command byte and high for a
parameter or pixel byte, and PB12 goes low before the byte and high after it.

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
| Volume | PC2 | ADC channel 12, a potentiometer: 0-100 % over 1741-3163 counts (read on a radio). The vendor quantizes the same reading to 0..15 and drives the chip's volume step |

The matrix settles 5 us after a row goes low. Pressing **PF3** shorts column 2 to ground, so a scan that reads the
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

The vendor firmware's own matrix scan drives all eight row lines low and then all but one high (active-low select) and
returns an internal code per (row, column), re-checking the column after a busy-wait:

| Row driven | PC5 low | PB1 low | PB2 low |
|---|---|---|---|
| 0 | 2 | 0x0D | 0x13 |
| 1 | 3 | 0x0F | 0x14 |
| 2 | 4 | 0x10 | - |
| 3 | 5 | 8 | - |
| 4 | 6 | 9 | - |
| 5 | 7 | 10 | - |
| 6 | 1 | 0x0C | - |
| 7 | 0x0B | 0x0E | - |

Those codes are internal, and they cross-check the key map above: the digit branch of the vendor's input dispatcher
turns code 1..10 into ASCII `0`..`9` by `(code + 0x2F)`, so code 1 is `0`, code 2 is `1` and code 10 is `9`; MENU is
0x0D, EXIT 0x0E, Up 0x0F, Down 0x10, P1 0x13 and P2 0x14. The vendor never returns 0 from the scan, and its busy-loop
argument is a cycle count, not a duration.

The encoder's direction is `PC9 == PC8` at each edge of PC8; the board samples both lines on every edge of either and
takes two steps per detent with the lines resting level. PA13 (the SWD data pin) is read as an input by the vendor's
boot probe but has no key in the board's map, so whether a key is fitted there is *not confirmed*.

### 3.3 Flash, RF and baseband

| Signal | Pin | Note |
|---|---|---|
| NAND chip select | PB8 | low = selected |
| NAND clock | PB14 | mode 0, 1 us per half clock |
| NAND data in | PB15 | the NAND's IO0, output from the MCU |
| NAND data out | PA15 | the NAND's IO1; both are inputs during a dual read |
| RF bus clock | PB3 | AT1846S SCLK |
| RF bus data | PB4 | AT1846S SDIO, bidirectional |
| RF bus select | PB5 | AT1846S SEN, low = selected |
| Baseband data 0-7 | PD8-PD15 | 8-bit host port, bit 0 on PD8 |
| Baseband CS / WR / RD | PD2 / PD3 / PD4 | Intel mode, all active low |
| Baseband HOBI | PD5 | input, low = the baseband has a word for the MCU |
| Baseband reset | PD6 | low = reset |
| Baseband wake / restart / sleep | PD1 / PD7 / PC7 | low = inactive |
| Baseband enables | PA8 then PC6 | both high before the reset is released |
| Baseband strap | PC12 | PIO1, held low at reset and then released to its pull-down |
| PA supply / bias | PC4 / PE6 | keyed in that order, 4 us apart |
| PA drive | PA4 | DAC0, 12 bits |
| Reference trim | PA5 | DAC1, the 26 MHz TCXO's pull |
| Receive tuning | PA6 | TIMER2 channel 0, a 12-bit PWM into the front end |
| DMR slot line | PD0 | input, interrupts on both edges; high while the baseband's slot is on air |
| Tone | PB9 | TIMER3 channel 3, analog (floating) while idle |

A baseband write holds CS low for the whole transfer and, per byte, drops WR, puts the byte on PD8-PD15, raises WR;
the chip latches on the rise. PD8-PD15 are outputs only while a write runs and inputs with pull-ups between. A read
drops RD and takes the port's high byte. Each strobe is held about 1 us: 30 ns strobes got no answer on a radio.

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
| I2C data / clock | PB6 / PB7 | software I2C: the RDA5802N at 0x10, an accelerometer at 0x1D |
| Accelerometer interrupt | PA9 | rising edge, the MMA8653FC's INT1 |
| GPS TX / RX | PA2 / PA3 | USART1, 9600 8N1 |
| Bluetooth TX / RX | PC10 / PC11 | UART3, 115200 8N1 |
| Daughterboard supply | PA1 | high = on |
| Unidentified | PC13, PE15 | driven by the vendor in the FM-tuner and Bluetooth paths; function *not confirmed* |

The vendor firmware's USB-FS device descriptor reports USB 2.0, class 2 (Communications), EP0 max packet 64, VID
0x28E9, PID 0x018A, bcdDevice 1.00 and one configuration, and its string descriptors say "GD32 Virtual ComPort in FS
Mode" and "GD32Microelectronics". An endpoint wrapper configures addresses 0x81, 0x82 and 0x03 with packet sizes 64, 64
and 8, but no direct caller for that wrapper was found, so the runtime endpoint set is *not confirmed*.

## 4. Display

An ST7735S-class controller behind an 8-bit 8080 bus, 160x128 addressed. The board's `st7735_bus_t` writes a byte,
strobes **PB13** low three times and high twice, and the driver sends the high byte first. `MADCTL` is 0x88 (MY | BGR),
so the controller walks the 128-line axis on the column-address register `0x2A` and the 160-line one on the row-address
register `0x2B`: the frame buffer's y is the panel's column and its x the panel's row, and a window's pixels run down a
column. The driver's `transpose` flag is set for it. `COLMOD` must be 0x55 (16 bits a pixel): the driver's built-in
tables send 0x05, which this controller reads as a different pixel format and renders as garbage.

The vendor init is `SLPOUT` + 120 ms, `B1`/`B2`/`B3` = 01 01 01, `B4` = 03, `C0` = 28 08 84, `C1` = C0, `C2` = 0C 00,
`C3` = 8C 2A, `C4` = 8A EE, `C5` = 0C, `MADCTL` 0x88, the `E0`/`E1` gamma pair, `COLMOD` = 0x55, then a window of
0x2A end 0x80 and 0x2B end 0xA0. That sequence is the board's own `st7735_t.init` table in
[display_d878uvii.c](../../boards/d878uvii/display_d878uvii.c); the board turns the display on with `0x29` after
clearing it, where the vendor's own init ends with `0x28` (display off) and switches the panel on later from a path that
is not identified.

| Item | Value |
|---|---|
| Reset | high 100 ms, low 100 ms, high 500 ms, then `SLPOUT` and 120 ms |
| Address window | 0x2A 0..127 (y), 0x2B 0..159 (x) |
| Fill | `0x2C`, then 0x5000 = 20 480 pixels, high byte first |
| Gamma | `E0` = 05 1A 0C 0E 3A 34 2D 2F 2D 2A 2F 3C 00 01 02 10, `E1` = 04 1B 0D 0E 2D 29 24 29 28 26 31 3B 00 00 03 12 |
| Panel on | `0x29` after the clear |

**Panel variants.** Two panel builds exist. PB11 reads a strap before it becomes the reset output, and that decides
the backlight curve. The vendor keeps five steps per variant on the 0x0FFF scale, with off a separate duty of 0:
`{0x0012, 0x0019, 0x0028, 0x0064, 0x0FFF}` (18, 25, 40, 100, 4095) and `{0x09F6, 0x0ABE, 0x0B22, 0x0B86, 0x0FFF}`
(2550, 2750, 2850, 2950, 4095). The second panel only lights above about 60 %, which is why it needs the higher table.
The board's own six-step tables are `{0, 40, 120, 400, 1300, 4095}` and `{0, 2600, 2950, 3300, 3700, 4095}`: the second
follows the vendor's range, the first does not, and neither is measured. The vendor reads PB11 as an input with a
pull-down and samples it twice 50 ms apart, both high selecting the second table; the board samples at 2 ms and 50 ms
and treats a disagreement as the common panel. Which strap value is which panel is *not confirmed*.

**Backlight.** PB0 is TIMER7 channel 1 as a complementary output: prescaler 3 (30 MHz), period 4095 (about 7.3 kHz), and
the compare register (TIMER7 + 0x38) is written inverted (`period + 1 - duty`) because the pin is the channel's
complement. The advanced timer's main output enable must be set or the pin stays dark however the duty is written.

**Shared bus.** The eight data lines are the keypad's rows, so every display write and every key scan take one lock, and
the scan puts the lines back as inputs when it finishes. The vendor firmware clears the eight data lines before it
switches the core clock, so that the transitions do not reach the panel.

## 5. External flash

A 2 Gbit SPI NAND on a bit-banged bus, page 2048 bytes, block 128 KiB (256 MiB in 2048 blocks, 64 pages a block). The
vendor firmware accepts Toshiba (`98`) and GigaDevice (`C8`) parts; this one answers `98 CB`. It needs the standard NAND
command set: `9F` ID, `0F`/`C0` status, `13` page load, `3B` dual cache read, `02` program load, `10` program execute,
`06` write enable, `D8` block erase.

| Item | Value |
|---|---|
| Column / row split | column = address & 0x7FF, row = address >> 11 |
| Status, read | fail when `(status & 0x30) == 0x20` |
| Status, erase / program | fail on bit 2 / bit 3 |
| Block lock | `0F` and `1F` at feature address 0xA0; the vendor clears bits 0x7C (mask 0x83) |
| Dual read | four clocks per byte: PA15 (IO1) is the high bit of each pair, PB15 (IO0) the low |
| Dummy byte | a GigaDevice part (`C8`) takes a five-byte `3B` cache read, a Toshiba one four bytes |

The vendor does not use physical addresses directly. A 504-byte map record holds a 125-entry source table of halfwords
at +0, the target table at +0xFA (250), a magic `0x55` at +0x1F4, a record index at +0x1F5, an entry count at +0x1F6
and a flag at +0x1F7. Translation substitutes the bits above bit 16 and keeps the low 17 bits, so a logical address is
not a flash offset. The vendor rejects a count above 0x59 (89). A 25-byte marker, `CHECKING BLOCK FOR VALID.`, sits at
logical 0x1FF00 and is what tells the firmware the map record is valid.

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

The vendor's own data, by logical address. Every store is an A/B pair 128 KiB apart with a marker pair deciding which
copy is live; an update erases the inactive copy and flips the marker.

| Logical | Content |
|---|---|
| 0x0000000 | the bank-map record (504 bytes, section above) |
| 0x01FF00 | the block-validation marker |
| 0x02500000 | the runtime settings object (0xF0 bytes), the APRS station-list tables and their header |
| 0x02501000 / 0x02521000 | the operator settings record, 0x106 bytes |
| 0x02501800 | APRS station-list entries, 8 bytes each, 32 of them |
| 0x02000000 | the 160x128 RGB565 boot picture, 0xA000 bytes |
| 0x02B00000-0x02BA0000 | boot-picture slots 1 and 2, with a marker at slot + 0x0A000 |
| 0x02CC0000-0x02EA0000 | record banks A-D (32-byte and 256-byte records, two copies each) |
| 0x02FA0000 / 0x02FC0000 | a settings block pair, written with a marker swap |
| 0x02FE0000 | the factory config block, 0x18 bytes |
| 0x02900000-0x02960000 | the contact store (index bytes and 0x18-byte records, A/B) |
| 0x02480000-0x024A0000 | group-list membership; 0x02480210 and 0x02480220 hold 13-byte bitmaps |
| 0x01000000 / 0x01020000 | zone channel membership, 250 zones x 500 bytes |
| 0x02540000-0x029A0000 | zone names, radio IDs, status messages, group-list names |

The boot picture is what the display's transparent-fill path reads: the vendor copies it from logical 0x02000000 into
internal flash 0x080F5800-0x080FF7FF at boot, and a pixel is `0x080F5800 + 2*((x*128 + y) & 0x7FFF)` byte-swapped. The
160x128 region is blank in the application image because it is written at run time.

Two cautions follow from the table above:

- **0x02000000 is the boot picture**, 40 KiB, and the vendor rewrites it whenever a user changes the boot image.
  RadioFoundry's block ranges above treat that region as "the codeplug and settings": nothing there may be erased
  blindly.
- The block-validation marker at 0x01FF00 is what tells the vendor firmware its bank map is valid. Erasing it makes the
  firmware rebuild the whole map, which is how a factory reset behaves.
- These are logical addresses. The bank map can point a logical range at a different physical block, so no logical
  address in this table may be used as a flash offset without translating it first.

## 6. Factory calibration

Two copies of one 128 KiB block, 0x02F60000 and 0x02F80000, of which 0x620 bytes are used. A copy is valid when its
last eight bytes end `55 55 AA AA` and do not start `AA AA 55 55`; the board reads A and falls back to B. The vendor
first-run marker `'w' 'w'` sits at 0x14.

| Offset | Size | What |
|---|---|---|
| 0x000 / 0x020 | 32 + 32 | UHF and VHF band blocks: 12-bit reference trim at +0 (UHF), the four power bases at +2..+5 (low, mid, high, turbo), deviation at +6..+8, the squelch base at +9, three 16-bit front-end tune points at +0x0A, +0x0C and +0x0E, the battery calibration byte at +0x11, and a run of seed bytes from +0x10 that a captured unit fills with `12 6A 03 00` before the `'w' 'w'` marker at +0x14 |
| 0x040 | 10 | analog-mode gains: transmit before and after the limiter, CTCSS, DCS, receive volume |
| 0x080 / 0x0C0 | 39 + 39 | the baseband's UHF and VHF blocks: converter offsets, last-word bases at +10/+12 (+14), the demodulator gain, and the codec's trims |
| 0x100 | 4 words | slot timing, with an `'f'` marker; without it the first two bytes are 0x00 0x6E |
| 0x140 / 0x160 / 0x180 / 0x1A0 | 12 each | four 12-byte records that look like packed nibble fields (e.g. `46 01 25 00 40 02 55 00 47 99 50 00`); the consumer is not read |
| 0x200 | 4 rows of 0x79 (121) at stride 0x80 | power flatness, one byte per MHz from 400 MHz, per level; index 60 (460 MHz) is the reference |
| 0x400 | 4 rows of 0x27 (39) at stride 0x40 | the same from 136 MHz; index 19 (155 MHz) is the reference |
| 0x500 / 0x520 | 20 / 25 | squelch flatness, 2 MHz steps (VHF) and 5 MHz steps (UHF); the references are index 10 (156 MHz) and 12 (460 MHz) |
| 0x5C0 / 0x600 | 30 / 32 | mostly `0xFF` in the one radio read; 0x5C0 holds a 10-byte prefix that reads like a serial number |

The vendor loader issues 22 reads, in this order, and these lengths are the authority for every block size:

| # | Offset | Length | # | Offset | Length |
|---|---|---|---|---|---|
| 1 | 0x000 | 0x16 | 12 | 0x280 | 0x79 |
| 2 | 0x020 | 0x16 | 13 | 0x300 | 0x79 |
| 3 | 0x080 | 0x27 | 14 | 0x380 | 0x79 |
| 4 | 0x0C0 | 0x27 | 15 | 0x400 | 0x27 |
| 5 | 0x040 | 0x0F | 16 | 0x440 | 0x27 |
| 6 | 0x100 | 0x09 | 17 | 0x480 | 0x27 |
| 7 | 0x140 | 0x0C | 18 | 0x4C0 | 0x27 |
| 8 | 0x160 | 0x0C | 19 | 0x520 | 0x19 |
| 9 | 0x180 | 0x0C | 20 | 0x500 | 0x14 |
| 10 | 0x1A0 | 0x0C | 21 | 0x5C0 | 0x1E |
| 11 | 0x200 | 0x79 | 22 | 0x600 | 0x20 |

Reads 19 and 20 are issued out of offset order. The loader then repairs two blocks: if the byte at 0x062 exceeds 0x11
it is zeroed, and if the byte at 0x0E1 is not `'f'` the block is replaced with `'f'`, 0x00, 0x6E. A block whose first
byte at 0x500 or 0x520 exceeds 200 (0xC8) is replaced wholesale from an ASCII string in program flash; those two blocks
carry a character-shaped payload, not a numeric curve.

**Endianness is per block.** The 32-byte band blocks and the 0x040 block are little-endian halfwords. The two 39-byte
baseband blocks are read big-endian (`(p[0] << 8) | p[1]`). The four 12-byte records and the 0x5C0/0x600 blocks have no
established interpretation.

`boards/d878uvii/rf_plan.c` turns that into the numbers the radio uses, and the host test in
`boards/d878uvii/tests/` covers each:

- **Transmit power.** `value = block[2 + level] + flatness[index] - flatness[reference]`, clamped to 0-255 and shifted
  left by 4 to the 12-bit DAC. Index is `f/1 MHz - 400` for UHF and `f/1 MHz - 136` for VHF.
- **Receive tuning.** Three points at block +0x0A, +0x0C and +0x0E, interpolated; UHF breaks at 400, 440 and 480 MHz
  and VHF at 136 and 155 MHz, and past the last point the value runs toward 0x1000. Clamped to 0xFFF.
- **Squelch.** The band's base minus 2 per level, plus the flatness reference minus the segment's entry. The segments
  are 5 MHz wide on UHF (reference index 12) and 2 MHz on VHF (reference index 10).
- **Reference trim.** The UHF block's 12-bit trim, to DAC1.

The vendor's arithmetic is the same shape, with three extras worth knowing:

- The power profile is one of four: `value = block[p + 2] + group[p][index] - group[p][terminator]`, where the group is
  the 121-byte UHF table for 400-520 MHz or the 39-byte VHF table for 136-174 MHz and the terminator is entry 60 (UHF)
  or 19 (VHF). For six of the eight curves the terminator entry is also the curve's minimum, so the correction is zero at
  the calibrated reference; the fourth VHF curve is the exception.
- A frequency in 22.0-22.5 MHz forces profile 1, and 20-30 MHz uses one constant instead of a curve.
- The DAC is driven in three steps (`value/3`, `2*value/3`, `value`) with a short cycle-count delay between them, not in
  one write.

Two derived ramps are built at boot: a 13-entry power ramp ending at 0x1000 and a 39-entry correction ramp ending at
0xFFF. The source notes record their three seed halfwords as `block[+0x10]`, `[+0x12]` and `[+0x14]` (hex), while the
three front-end tune points and the default block's halfwords sit at +0x0A/+0x0C/+0x0E. Whether the ramps read the same
triple as the tune points or the one above it is *not confirmed*.

The factory-default writer puts 22 bytes (0x00-0x15) into block A at 0x02F60000, at these offsets:

| Offset | Bytes | Meaning |
|---|---|---|
| +0x00 | 6C 07 | reference trim 0x076C |
| +0x02..+0x05 | 35 3F 49 5A | the four power bases |
| +0x06..+0x08 | 2A 12 0C | deviation (voice, CTCSS, DCS) |
| +0x09 | 71 | squelch base |
| +0x0A / +0x0C / +0x0E | 6C 02, D3 08, 0F 0E | the three tune points, halfwords 0x026C, 0x08D3, 0x0E0F |
| +0x10 / +0x11 | 1D, 61 | 0x1D, and the battery calibration byte 0x61 (97, so the vendor's `- 100` gives -3) |
| +0x12 | 00 | the index the loader clamps to 0x11 |
| +0x13 | 00 | not described in the notes |
| +0x14 / +0x15 | 00, 00 | the first-run marker position, written zero |

A calibrated unit's block A differs in the same bytes: the capture read `04 06` for the trim (not 0x076C), profile
bases `45 5E 6F 84` (not 35/3F/49/5A), and `12 6A 03 00 77 77` at +0x10..+0x15. The last two bytes of that run are the
`'w' 'w'` first-run marker, at exactly the position the default writes zero. That is the expected difference between a
default and a calibrated block.

**The ramp seeds collide with the marker position.** The notes give the two derived ramps' seed halfwords as the words at
+0x10, +0x12 and +0x14 of the band block. In the captured unit the word at +0x14 is `'w' 'w'`, which cannot be a ramp
value. Either the third seed is not used as a seed or the seeds are elsewhere. *Not confirmed*; the way to settle it is
to read the two ramp builders' own literal offsets, or to write a known value into each of the three words on a bench
radio and watch the DAC.

A factory reset also rewrites the 0x040, 0x100 and 0x140-0x1A0 blocks and the 0x02FE0000 config block from program-flash
constants. A four-byte calibration version compared against a program-flash constant decides whether the derived stores
are stale.

## 7. Transceiver

The AT1846S takes an 8-bit address (bit 7 set to read) then 16 data bits, MSB first, on SEN/SCLK/SDIO. A write is
register (7 bits), value high byte, value low byte, with SEN low for the whole burst; a read sends `register | 0x80`,
switches SDIO to an input, clocks 16 bits in and restores the output. Data changes while SCLK is low and is sampled on
the rising edge, so the bus is mode 0. The vendor has 53 functions writing 324 values to 85 distinct registers, all in
0x00-0x7F.

The board writes the reference-oscillator start-up table (26 MHz: register 0x04 = 0x0FD0 among others), runs the
chip's own calibration (0x30 = 0x4006, then 0x27 = 74A4, 7CA4, 6CA4), sets the page-1 AGC table, and then per mode:

| Register | Receive | Transmit |
|---|---|---|
| 0x0A | 4380 (narrow) / 43A0 (wide) / 4381 (digital) | 3BA0 / 3BA0 / 3BA1 |
| 0x41 | - | 070F, microphone gain |
| 0x44 | 09F9 | 09FF / 09FF / 0BFF |
| 0x58 | 8085 / 8085 / 80E5 | 8405 / 8405 / 80E5 |
| 0x40 | 0030 | 0030 |

The full start-up table the board sends, after the shared driver's own init:

| Register | Value | Register | Value |
|---|---|---|---|
| 0x04 | 0FD0 | 0x54 | 2A18 |
| 0x0A | 4380 | 0x55 | 0081 |
| 0x31 | 0031 | 0x57 | 1C00 |
| 0x40 | 0030 | 0x58 | 840D |
| 0x41 | 470F | 0x59 | 0C50 |
| 0x42 | 1036 | 0x5A | 0CDD |
| 0x43 | 00A9 | 0x63 | 3FFF |
| 0x44 | 09F9 | 0x67-0x6E | 0000 (0x6A = 0410) |
| 0x45 | 100F | 0x77 | 2284 |
| 0x47 | 7F2F | 0x78 | D984 |
| 0x4F | 2C62 | 0x79 | 1E3C |
| 0x53 | 0094 | | |

Page 1 carries the receiver's AGC steps in registers 0x07-0x0F: `020C 0214 030C 0314 0324 0344 1344 1B44 3F44`.

**Frequency.** Registers 0x29 (high) and 0x2A (low) hold a 32-bit word equal to `freq10Hz / 6.25`, i.e. `(freq10Hz <<
4) / 100`. Register 0x05 is a three-valued band selector: 0x8543, 0x8643 or 0x8763. The board's own table takes 0x8543
at every multiple of 6.5 MHz, where a harmonic of the 26 MHz reference lands on the channel.

**Register 0x1F** is a bit-field control register with a shared shadow in SRAM. Four 2-bit fields move together as `11`
(enabled) or `10` (disabled): bits 15:14, 11:10, 9:8 with 1:0, and 7:6. A fifth field, bits 3:2, is written by its own
function. Which setting each field selects is *not confirmed*; the vendor's cold-boot sequence uses bits 15:14 for a
"below 16.5 MHz or above 30 MHz" gate and bits 11:10 for the UHF/VHF choice.

**Register 0x30** is the most-written register (40 writes). The vendor writes two consecutive values per case: a group
select in the high byte (0x40 or 0x70) crossed with one of eight low bytes (0x96, 0xB6, 0x16, 0x36, 0x86, 0xA6, 0x06,
0x26), plus the pairs 0x4006/0x4046 and 0x7006/0x7046. A single persisted settings byte picks the group, so that byte
is the most consequential unknown field on the radio path.

**Tuning.** A per-channel burst writes registers 0x4A and 0x4D with the same value (`code * 10`), 0x4E's top two bits
(0x4000 / 0x8000 / 0xC000 for band selectors 2/3/4), clears bit 3 of 0x58, and sets the low six bits of 0x3A to 0x21
(0x28 in the alternate profile). Register 0x59 carries a 10-bit figure at bits 15:6 and a 6-bit index at 5:0, and the
per-band deviation level uses it. A 34-entry halfword ramp in program flash (0x0276 to 0x06F3, strictly increasing) is
searched per channel index to pick a register-0x5B offset code and a tuning profile.

**Receive status.** Register 0x1C bit 1 is the signal-present flag, register 0x1B's high byte is a signal metric used to
rank scan-list entries, and register 0x21's low nibble is compared against 6 (primary) or 10 (secondary) to set the
squelch-open flag. Register 0x3F carries the squelch threshold in bits 15:8, with 0x2800 as the chip default. The
volume step is register 0x44 bits 11:8, 0..15; the vendor's receive setting holds step 9.

**Two chip revisions** exist. The N version needs register 0x0F = 0x8C24 and 0x13 = 0xB100 where the S version has
0xA100; a `1846N` string in a calibration page picks it. The board does not choose between them yet, and sends the
S/N-agnostic 0x8C24/0xA100 pair.

The chip's own GPIO pins switch the RF board, and the MCU has no other control over them: GPIO3 mutes the microphone,
GPIO0 and GPIO4 enable the receive front end above and below 300 MHz, GPIO5 selects the transmit path above 300 MHz,
GPIO7 the 165-300 MHz transmit filter, and **GPIO2 powers the GPS** (`d878uvii_gps_power()`, the only one of these the
board writes so far).

Register 0x1F holds two bits per pin, `2 * pin`: GPIO0 at 1:0, GPIO1 at 3:2, GPIO2 at 5:4, GPIO3 at 7:6, GPIO4 at 9:8,
GPIO5 at 11:10, GPIO6 at 13:12, GPIO7 at 15:14. `11` drives the pin high and `10` drives it low: the GPS supply, which
only comes up with its pair at `11`, settles it on a radio. The driver's start-up table leaves `0x1001` there, GPIO0 and
GPIO6 at `01`, which the chip reads as its own function rather than the MCU's.

`band_select()` in `boards/d878uvii/radio_d878uvii.c` selects a band by driving one pin of each pair high and the other
low, from both `rx()` and `tx()`, so neither path is left on the band of the last transmission. Both halves are confirmed
on the radio at 1 W into a dummy load: `diag`'s `1f` field reads `1E33` receiving 446.500 (GPIO0 and GPIO5 high),
`DB32` transmitting 145.500 (GPIO4 and GPIO7 high), and flips back on retune.

**Keying.** PE6, then PC4, then 4 us, then DAC0. Unkeying is the reverse: DAC0 to 0, 4 us, then both gates off. Low
and mid power write the DAC straight. High and turbo play a 124-entry envelope: 0..511 over the rise and back down over
the fall, each entry scaled by the level's DAC value (`(entry * value) >> 9`) and each step followed by a dwell loop
(500 units on the rise, 210 on the fall, as the vendor's defaults). The board uses a 64-step raised cosine instead:
delay 180 us, rise 2300 us, hold 270 us, fall 1000 us, scaled to the level's DAC value. The slot line PD0 starts and
stops the ramp for a DMR burst, which is what `sct_pa_gate.h` sequences on top: the PA comes on 5750 us after the line
rises, the DAC goes to 0 5000 us after it falls, and the bias opens 800 us after that.

The vendor's PD0 handler is the reference for the ordering: on the rising edge it sets PE6 and PC4, waits 4 units, then
writes the DAC (the envelope if the channel's power class is 2 or 3, the plain value otherwise); on the falling edge it
writes DAC 0, waits 4, clears PC4 and then PE6. The handler runs only while the transmit flag is set and the channel
permits it.

## 8. Audio

The MCU is not in the audio path: the baseband's codec feeds the amplifier through I2S, and the SCT3258 configures the
TLV320AIC3204 over its own I2C (PIO0 = clock, PIO1 = data, 16-bit stereo at 24 kHz per the SCT3258 datasheet). The board
has two switches, **PA7** (the amplifier's enable, high = on) and **PE0** (the route, high = the codec's output), and
nothing else. That is why the board sets `CAP_NO_PCM` and `BOARD_NO_PCM`: there is no sample stream for the MCU to read
or write, so the microphone level for VOX is unavailable and VOX is not written.

| Item | Value |
|---|---|
| Amplifier | HM8872, 8 W, SD pin active-high shutdown, MODE pin high = class D and low = class AB (datasheet) |
| PA7 | the amplifier's enable, high = on. Up while the radio is on and the volume is not zero; cleared at volume 0, as the vendor's own set-up does. It is **not** switched per sound: the HM8872's switch-on is set by the capacitor on its VBYP pin and takes far longer than a 25 ms key beep, so a beep never got through an amplifier switched on for it (it was heard only while broadcast FM had the amplifier up already) |
| PE0 | the route, high = the baseband's codec output reaches the amplifier. Follows the sound (channel audio, the tuner, or a beep), so the codec's own hiss stays off the speaker |
| Boot state | the board raises PA7 and leaves it up with the volume (PE0 cleared until something plays) |

**The baseband's voice path.** The SCT3258 carries the analog audio (the RF chip's demodulated FM, and the beeper's tone
on PB9, which is its audio input) through its codec, and it only does so with its analog path selected. Its own start-up
leaves the digital vocoder selected, so an FM channel is silent until the radio sends `VOCODER_SEL` = `0x10`, `PROCESS_MODE`
= `0x80` and `ANALOG_CONFIG` (`0x3C`: a flags byte, `0xC2` wide or `0xC0` narrow, then ten calibrated gains from the
calibration at `+0x040`). DMR wants its own vocoder and layer 2 back (`VOCODER_SEL` = `0x04`, `PROCESS_MODE` = `0x02`).
Confirmed on the radio: with these in place broadcast FM audio plays; without the analog selection it was silent.

**Beeps.** The beeper is the MCU's own tone on PB9 (below), not a sample stream, so it takes the analog path through the
codec like received audio. It needs the amplifier up, which PA7 is for the whole time the radio is on: that fixed key
beeps that were heard only now and then (only with broadcast FM playing, which had PA7 up already). Confirmed on the
radio: key beeps sound reliably with nothing playing.

**Tones.** PB9 is TIMER3 channel 3 in PWM mode 1, period 1561 with prescaler 0, so 120 MHz / 1562 = 76.8 kHz. The
vendor turns one bit per 64-sample block, which is 1200.4 baud, and builds each block from a 360-entry sine table: one
cycle per block is 1200 Hz (mark) and 35 samples per cycle is 2195 Hz (space), continuous-phase, LSB first, NRZI with a
transition on zero, a stuffed zero after five ones, and CRC-16/X.25 (polynomial 0x8408, init 0xFFFF, final complement).
That is Bell 202 AFSK for APRS. The samples reach the timer through DMA0 channel 6 (peripheral address 0x40000840, i.e.
TIMER3's channel-3 compare register) into two 0x80-byte buffers that alternate on the half and complete interrupts.

The beeper uses the same register: a 32-entry volume curve in program flash (0x0809F6A6) scaled by the volume nibble and
written to TIMER3's channel-3 compare.

**DTMF decode.** TIMER5 samples ADC channel 0 (PC0) with period 0x33F1, i.e. 120 MHz / 13298 = 9023.9 Hz, and the
vendor runs single-bin DFTs at these steps (`f = fs * step / 65536`):

| Step | Frequency | Tone | Step | Frequency | Tone |
|---|---|---|---|---|---|
| 0x13C5 | 696.87 Hz | 697 | 0x224C | 1208.95 Hz | 1209 |
| 0x15D8 | 769.98 Hz | 770 | 0x25E6 | 1335.91 Hz | 1336 |
| 0x182B | 851.91 Hz | 852 | 0x29E6 | 1476.91 Hz | 1477 |
| 0x1AB1 | 940.86 Hz | 941 | 0x2E53 | 1632.91 Hz | 1633 |

A ninth bin at 0x1E4C (1067.95 Hz) sits between the groups and is used as a rejection check. Two matching frames are
required before a digit is accepted.

Battery: channel 11 through a 4:1 divider, 4095 counts = 13.2 V, with an offset byte in the settings records
(`(byte - 100) * 10` mV, 100 = none). The board's low and critical thresholds are 6.85 V and 6.45 V for the 7.4 V pack.
The vendor reads the same channel through DMA into a three-halfword buffer, scales it `(value * 0x528) >> 12`, adds the
calibration byte at block A +0x11, subtracts 100, and averages eight bursts; the result drives a four-step bar with
hysteresis and freezes while transmitting, so the bar does not follow the pack's sag during a burst.

The volume knob is channel 12, quantized to 0..15: below 0x79 is 0, at or above 0xF60 is 15, and the middle range is
`(value - 0x78) / 0x112`, with a 0x31-count hysteresis on the way down. PC0 (channel 10) is sampled by the DMA but never
read as a level; it feeds the DTMF and tone decoders instead.

## 9. Baseband

The family page has the host port, the boot block and its hash ([hardware-anytone.md](hardware-anytone.md) 2). This
board's own lines are PD1 (wake), PD7 (restart), PC7 (sleep) and the reset sequence: both enables high, PC12 and
PIO1 low, 200 ms off, then reset high for 100 ms, low for 500 ms, high, and PIO1 released to its pull-down input.
`modem_d878uvii.c` runs it and loads the block from the image's `__codec_slot`.

| Item | Value |
|---|---|
| Supply off time | 300 ms with every line low, so the chip powers up from cold after an MCU warm reset |
| Reset | RSTN high 100 ms, low 500 ms, high; 100 ms for the chip's ROM to start |
| Strap | PIO1 driven low through RSTN's rise selects the Intel bus; a pull-down alone loses to the chip's side |
| Boot answer | about 2.15 s after the block on this radio, measured at HOBIB |
| Strobe | 1 us per half cycle |
| Identity | the chip answers product, hardware, software, customer ID and serial as TYPE 3 packets |

The vendor uploads the boot image from program flash at 0x080DDCC6 (0x800 bytes) and has four variants that assemble
about 0x800 bytes from three blobs, replacing one or two bytes; mode 0 sends the block as stored. The chip's own GPIO
and PIO lines are as the family page describes: PIO0/PIO1 are its I2C master to the codec, PIO2 resets the vocoder and
PIO3 carries the 60 ms slot signal that PD0 sees.

For DMR the vendor uses the chip's layer-3 "easy mode" for voice: it sets `DMR_FLC`, `DMR_CC`, `DMR_CALLED_ID_BCD`,
`DMR_OWN_ID_BCD`, `DMR_CALL_OPTION`, `DMR_CALL_SLOT`, `DMR_OFFSET` and starts calls with `DMR_CALL_START`. It also uses
`VOCODER_IO_SET` and 36-byte `CHAN_D` payloads for call recording and playback, which is what makes a recorded call
transmittable; the family page has the details.

The trims the chip takes from the calibration (section 6) are the ones that decide whether a transmission lands on the
repeater's grid and carries the right deviation:

| Field | From | On this radio |
|---|---|---|
| `MOD_GAIN` | the band's baseband block at +0x10, MSB first, Q16.11 | `0x0DAC` on both bands, +4.7 dB over the chip's 0 dB |
| `DMR_OFFSET` | eight bytes at 0x100, written only when the marker byte after them is `f` | `00 6E 02 D0 02 D0 02 D0` |
| `DIGI_SPK_GAIN`, `DIGI_MIC_GAIN` | the UHF baseband block at +0x19 and +0x1B | `05 46` and `07 D0` |

`MOD_GAIN` is what sets the deviation: the chip at its own 0 dB gives 1255 Hz where DMR wants 1944, so a radio without
it transmits a signal that is heard but hard to decode. The slot timing's second byte is the burst's lead: at a power
level whose output switches rather than ramps it moves by 20 steps of 41.7 us, which is why the low levels get the
timing plus that shift. `diag`'s `bcal` line shows what the chip was set up with; `mg 0800` there is the chip's own
0 dB, which is what goes out when no calibration was read.

## 10. GPS, Bluetooth and the FM tuner

- **GPS**: USART1, 9600 8N1, NMEA. The module's supply is the AT1846S's GPIO2, so it is only on while that is set. The
  vendor recognises two module families and sends each its own configuration: `$PMTK` (MediaTek) or `$PCAS` (CASIC,
  which announces itself with a `$xxTXT` sentence). The board sends the CASIC set: one fix a second, GGA and RMC only,
  GPS alone.
- **Bluetooth and APRS (Plus)**: UART3 at 115200 8N1 to the daughterboard, which runs its own firmware and answers AT
  commands (`CONN?`, `PIN?`, `DNAME?`, `VER?`, `LESCAN=`, `SPKGAIN=`, `MICGAIN=`, `AUDIO=`, `AGHF=`, `BTON`, `BTOFF`,
  `+PTTKEY`, `+PTTBATT`, `ADATA=`, `DATA=00,`). The vendor probes with up to five `AT+VER?`, then sets the gains and
  turns the speaker path off. A line starting with `+APRS:` switches the same UART into KISS frame collection: the
  vendor looks for `0x03` `0xF0` `0x7E`, copies the frame out, verifies the AX.25 FCS and decodes the payload by type
  (position, Mic-E, object, item, message, weather, status, telemetry, third-party), each gated by its own receive-enable
  bit. On this radio APRS receive is therefore a stream from the daughterboard, not the MCU's AFSK.

  Two hardware facts settle the link, both confirmed on a radio. **PA1 is the module's supply** (high = on), so it is
  driven before anything is sent. **The daughterboard answers nothing until it hears its wake frame** `EE 01 06` three
  times about 100 ms apart, and it forgets the frame whenever its supply comes back, so the frame is sent every time the
  module starts, not once at power-on. With both in place the module answers: four `OK` lines and `+AGHF:0` end a
  set-up of `PIN?`, `LENAME?`, `CONN?`, `AGHF?`, `AUTOCONN=1`, `MICGAIN=230`, `SPKGAIN=235` and `SPKEN=0`, and the
  radio is in the AG role, the one a headset connects to and hears the radio through. `AT+VER?` is answered `OK`
  rather than with a `<+VER:>` line, so the module's version string stays empty.

  Not written, in this order of difficulty: the module's analog audio path (`AUDIO=1` and `SPKEN=1`/`MICEN=1`, so no
  audio flows to a headset yet); discovery and pairing from the radio (`+SCAN`, `+CONN=<address>`, `+PIN`, and
  `HFDISCOVER=1`); the HF role (`AGHF=1`), which needs the codec's mixer set by the baseband and is therefore blocked
  below this firmware; and the KISS APRS receive path.

### 10.1 Debug link keys

The `board` section carries what the Bluetooth link is doing, which no other part of the radio can show: the session's
state, whether the module answered, the user's setting, the module's and the daughterboard's version strings, the APRS
frame counts, the role `+AGHF` last reported and how many links are up, the line, error, key and restart counts, and
the last five lines the module sent (`bt.last` newest, then `bt.last1` to `bt.last4`). The lines are the ones to read
when a set-up does not get where it should: the module answers in its own words.
- **FM broadcast**: RDA5802N on the software I2C at 0x10, its audio into the same amplifier. No AM.

The FM tuner's protocol, for the record: a transfer carries no register address. A write starts at 0x02 and takes the
registers in order as high/low byte pairs (the vendor's frame is 0x02-0x05, 8 bytes; ours is 0x02-0x07, 12 bytes), and a
read of four bytes returns registers 0x0A/0x0B. Register 0x00 (the chip ID) is not in the read frame, so the tuner is
identified by its status registers answering at all. `reg 0x02 = 0x0002` is a soft reset; 0x8000 powers the tuner down.
The channel word is `reg 0x03 = (((f - 7600) / 5) & 0x3FF) << 6 | 0x1A`, which with BAND = 10b and SPACE = 10b is
76.0 MHz + 50 kHz x channel; the low nibble of register 0x05 is the volume. The vendor's 64-byte init image begins
`80 00 8b 9a 04 03 85 af 00 00 5e c6 50 96`; its register-by-register meaning is not bit-verified. The board drives
the tuner with the shared RDA580x driver (`rda580x_hal_init(&cfg, RDA580X_RDA5802N)`) at 87.5-108 MHz.

## 11. Update mode and recovery

The vendor bootloader at 0x08000000-0x08003FFF has a USB CDC update mode (28E9:018A) that takes a plain image at
0x08004000, 32 bytes at a time, with a checksum per frame, and answers 921600 baud. That protocol is what
[tools/anytone_update.py](../../tools/anytone_update.py) speaks, so no new loader is needed for this radio.

To enter it: connect the cable with the radio off, hold **PTT** and the **top key**, then switch the radio on; the red
LED blinks and the update screen shows. The vendor firmware's own description names that key the green one, but the
bootloader reads PA10 and PB2, which is PTT and the top key; the board's key map and the update tool assume those two.
The vendor's own boot probe for this combination requires PA10, matrix code 0, PB1 and PE14 all low at once, debounced
5 ms.

The update mode answers the model name **D878UV2** (seven bytes, then the hardware and version bytes), which is also
what the radio's version text carries. Only that name installs this board's image.

The application-side programming protocol, for anyone reading a radio over the CDC port:

| Code | Action |
|---|---|
| 0x0C | NAND read: reply is the address, the data, an 8-bit sum and 0x06 |
| 0x0D | NAND write header: 8-bit sum check, 0x10-byte chunks staged into 1 KiB pages |
| 0x12 / 0x13 | calibration write, by index and by pair |
| 0x14 / 0x15 | calibration read: live values (ADC average, accelerometer status, Bluetooth flag) and cached values |
| 0x16 | start or end a transmission |
| 0x17-0x1A | 12-byte calibration block writes, then a save to NAND |
| 0x21 / 0x22 | write and read back a 0x30-byte VFO channel block |
| 0x23 | DMR and channel settings by sub-index |
| 0x25-0x27 | record counts, contact records, NAND range reads |
| 0x28 | checksummed write into the 0x02FA0000 block pair, with a marker swap |
| 0x2A | enter programming mode (reply `51 58 06`) |
| 0x2C | 16-byte read from 0x2000B706 |
| 0x2D | switch to phase 4 |

The 0x28 path also accepts a magic string, `1846N`, at 0x02FA0120 and, on a match, writes AT1846S register 0x0F =
0x8C24. What that marker means is *not confirmed*; it is the same register the N revision needs.

## 12. RTC and timekeeping

| Item | Value |
|---|---|
| Block | RTC at 0x40002800; `+0x00` INTEN, `+0x04` CTL, `+0x08`/`+0x0C` PSCH/PSCL, `+0x18`/`+0x1C` CNTH/CNTL, `+0x20`/`+0x24` ALRMH/ALRML |
| Clock | 32768 Hz LXTAL, prescaler 0x7FFF, so the counter is seconds |
| Backup domain | PMU_CTL bit 8 write-enable, RCU_BDCTL bits 15/16 for the clock and backup write |
| Persistence marker | BKP register 1 reads 0x6060 after cold bring-up and 0x5050 after a user time set; both are accepted as valid |
| Default time | 2020-05-27 10:00:00 |
| Alarm | the alarm writer exists but has no caller in the vendor image, so the comparator is never armed |

The calendar record is nine bytes: hour, minute, second, a padding byte, a 16-bit year at +4, month at +6, day at +7
and an extra byte at +8. Conversion is from a Unix epoch in seconds with a per-day cache; the timezone table is 52
unsigned 32-bit entries, 24 negative offsets, zero, then 24 positive ones in 30-minute steps, i.e. plus or minus 12
hours, indexed by a settings byte whose values above 0x17 subtract instead of add.

The 1 Hz interrupt is a software timer bank, not just a clock: it decrements nine countdowns behind one shared
"not busy" gate, including the man-down delay (one per second, loaded from the settings) and the transmit time-out.

Whether this radio has the 32768 Hz crystal and a backup cell is *not confirmed*. If either is missing, the marker is
lost on every power cycle and the radio shows the set-time prompt at boot.

## 13. Timers, DMA, ADC and DAC

The vendor firmware uses these on-chip blocks. GD32 numbering; the platform's `MCU_TIM(n)` is the same block as the
GD32 manual's `TIMERn-1`.

| Block | Base | Use |
|---|---|---|
| TIMER2 | 0x40000400 | channel 0 on PA6, PWM mode 1, period 0xFFF, prescaler 0: the receive front end's tune voltage (about 26 kHz at 108 MHz APB1) |
| TIMER3 | 0x40000800 | channel 3 on PB9: the tone and AFSK output; compare at +0x40 |
| TIMER4 | 0x40000C00 | tone digit periods; its update interrupt drives a table-based output on TIMER3 |
| TIMER5 | 0x40001000 | ADC tone sampler: 0x33F1 for DTMF, 0x29D9 for period measurement |
| TIMER6 | 0x40001400 | a second software timebase beside SysTick; 10-tick housekeeping |
| TIMER7 | 0x40013400 | channel 1 on PB0: the LCD backlight, compare at +0x38 |

| Item | Value |
|---|---|
| DMA0 channel 1 | ADC0 into a three-halfword buffer at 0x20001048, circular |
| DMA0 channel 6 | TIMER3 channel-3 compare from a 0x80-byte buffer, two alternating buffers, half and complete interrupts |
| ADC0 | 0x40012400, ADCCLK = AHB / 8 = 15 MHz, scan and continuous, ranks 1-3 = channels 10, 11, 12 (PC0, PC1, PC2), sample time selector 5 (71.5 cycles) |
| DAC | 0x40007400; channel 0 (PA4) at +8, channel 1 (PA5) at +0x14; the vendor writes `(value << 4)` so a 12-bit code sits in the top bits |
| Watchdog | FWDGT at 0x40003000: key 0x5555, prescaler, reload, key 0xAAAA, key 0xCCCC |

The board's own configuration differs in two places worth recording: the receive-tune PWM runs at prescaler 119
(1 MHz, about 244 Hz period) rather than the vendor's 26 kHz, and the DAC is written as a plain 12-bit right-aligned
value.

## 14. Interrupts and priorities

The vendor's vector table is at 0x08004000; `n = 16 + irq` gives the slot. The handlers this board's peripherals
depend on:

| IRQ | Source | Handler role |
|---|---|---|
| 3 | RTC | one-second flag: calendar update, nine countdowns, man-down delay |
| 6 | EXTI0 (PD0) | the baseband's slot line: key and unkey the PA, play the DAC envelope |
| 17 | DMA0 channel 6 | refill the tone/AFSK buffer on half and complete |
| 20 | USB FS | endpoint events and the frame-forward path |
| 23 | EXTI9_5 (PC8, PC9, PA9) | encoder edges, accelerometer INT1 |
| 38 | USART1 | GPS receive |
| 42 | EXTI18 | clears its pending bit only |
| 50 | TIMER4 | tone state machine |
| 52 | UART3 | Bluetooth and APRS receive |
| 54 | TIMER5 | tone sampler |
| 55 | TIMER6 | the software tick |

The vendor sets the priority grouping to 4 preemption bits, EXTI0 to the highest level (0/0) and EXTI9_5 to 9/3. The
board puts EXTI0 and the burst timer above the RTOS's syscall level (priority 3) so that a critical section cannot delay
a PA edge, and the encoder at 6. A single priority level for a source is a board choice, not a vendor fact.

## 15. Open items and next experiments

What is verified:

| Item | How |
|---|---|
| The board boots, enumerates as 28E9:018A and draws its screen | on the radio |
| Key matrix map, including PF3 on PB2 with all rows high | a capture on the radio, cross-checked against the vendor's matrix codes and its `(code + 0x2F)` digit mapping |
| The panel needs `COLMOD` 0x55 and `MADCTL` 0x88 with a transposed frame buffer | the panel renders on the radio |
| Front-panel LEDs: PE3 green, PE4 blue, PE5 red | confirmed on a radio with the vendor firmware |
| Baseband boot timing, ~2.15 s after the block | measured at HOBIB on the radio |
| NAND ID `98 CB`, 2 Gbit, 2048-byte pages, 128 KiB blocks | read from the radio |

What is not, and the experiment that would settle it:

| Item | Experiment |
|---|---|
| Which panel build the PB11 strap selects, and its backlight curve | log `d878uvii_panel_variant()` on both builds and find the table that lights from 0 % |
| AT1846S N or S revision | read register 0x0F/0x13 back and compare with the `1846N` calibration marker |
| The RF board's routing: GPIO0/GPIO4 receive switches, GPIO5 and GPIO7 transmit filters | write the chip's GPIO registers and measure the band edges and the power at each band's ends |
| The shaped high/turbo ramp | scope DAC0 against PD0 on a DMR burst and compare with the vendor's 124-entry tables |
| GPS power through the AT1846S's GPIO2 | find the register that drives the chip's GPIOs, then measure the module's supply |
| The battery divider's exact ratio and the calibration offset byte | measure the pack at three voltages against the ADC counts; the +0x11 byte and the -100 constant are known, the divider is not |
| The receive-tune PWM's voltage against frequency | measure PA6 at several channels and compare with the three calibration points |
| The squelch threshold mapping | compare `rf_squelch()` with the carrier level at which the chip reports signal on each level |
| Which daughterboard build a radio has, and the CMX865A path | `AT+VER?` over UART3 and the `+APRS:` stream; the two builds differ in their modem wiring |
| Whether a 32.768 kHz crystal and a backup cell are fitted | cut the power for a minute and see whether the RTC marker survives |
| PA13 as a fourth direct key | read PA13 with every row high and with PTT released |
| PC13 and PE15's function | trace them with the vendor firmware running, then with the board driving them |
| The 12-byte calibration records at 0x140-0x1A0, and the 0x5C0/0x600 blocks | correlate with a calibrated and a factory-default radio |
| The AT1846S register-0x1F field meanings, and register 0x30's group byte | change one field at a time and measure the audio path and the output power |
| The codec's per-band trims in the baseband calibration blocks | read them from a calibrated radio and compare with the nominal values the board sends |
| The HM8872's MODE pin | PA7 is the enable (high = on, settled by the beeps); which line selects class AB or class D is untraced |
| The beep's level curve | compare the board's square wave against the vendor's 32-entry envelope at a few volume steps |
| The ramp-seed offsets in block A | the notes' +0x10/+0x12/+0x14 collides with the `'w' 'w'` marker at +0x14; find the offsets the two ramp builders actually read |

Not written yet, and what each waits on:

- The AT1846S revision choice, the per-band transmit filters (GPIO5, GPIO7) and the receive front-end switches
  (GPIO0, GPIO4): the chip's tuning table covers the frequency but not the RF board's routing, and the register that
  drives the chip's own GPIOs is not in the board's table.
- GPS power through that same register, and the daughterboard's Bluetooth and APRS paths beyond the AT-command session.
- VOX: no MCU microphone level, since the codec never passes a sample stream to the MCU.
- FM transmit tones: the chip's tone registers (0x57 deviation, 0x59) are not measured on this chip.
- The baseband's codec trims from this radio's calibration block: the board sends the family's nominal values until the
  per-band baseband blocks at 0x080/0x0C0 are read from a calibrated radio.
- The man-down feature: it needs the accelerometer fitted and the vendor's orientation debounce reproduced.
- The shaped high/turbo ramp: the board's 64-step raised cosine has the vendor's timings but has not been checked keyed,
  and the DMR gate timings in `sct_pa_gate.h` were measured on another radio of the family.

## 16. What is deliberately left open

These are known gaps rather than errors. Each is listed so the next engineer does not re-derive it:

| Gap | Why it stays open |
|---|---|
| AT1846S register semantics | The datasheet on file has no register map; only the bus timing and the values the vendor writes are known. Every register role in section 7 is inferred from firmware behaviour |
| Register 0x4A / 0x4D / 0x4E / 0x59 quantities | The arithmetic is read exactly, but the physical quantity (bias, gain, filter) is not established |
| Register 0x1F field meanings | Five 2-bit fields are observed moving as `11`/`10`, and their selectors are unknown |
| The 34-entry flash ramp at 0x0809F640 | It is strictly increasing (0x0276 to 0x06F3) and indexed per channel, but what it encodes is not established |
| The 12-byte calibration records at 0x140-0x1A0 | They look like packed nibble fields and no consumer was read |
| Blocks I/J (the ASCII-fallback blocks) | The vendor replaces them wholesale from an ASCII string when their first byte exceeds 200; the purpose is not established |
| The `1846N` marker's meaning | It is checked at USB address 0x02FA0120 and, on a match, writes register 0x0F = 0x8C24. That is the same write the N revision needs, but the link is inferred |
| Which panel the PB11 strap selects | The two tables and the sampling are known; the mapping is not |
| The daughterboard build a radio has | Both builds are documented from their own firmware; the radio-side probe does not distinguish them |
| The GPS module's part | Two families are documented (ATGM336H / T3RV1, MediaTek and CASIC command sets) and the vendor firmware sends either; which one this radio has is not confirmed |
| The exact battery divider ratio | The ADC scaling and the calibration byte are known, the resistor ratio is a hardware property and is not measured |
| Whether the RTC crystal and a backup cell are fitted | The vendor's code assumes both; nothing in the firmware says they are present |
