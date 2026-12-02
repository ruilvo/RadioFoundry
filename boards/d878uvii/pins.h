// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D878UVII Plus pin map (GD32F303VGT6). Each pin is a port and a bit mask; docs/spec/hardware-d878uvii.md
// records what each one drives and how the wiring was established.
#ifndef D878UVII_PINS_H
#define D878UVII_PINS_H

#include "mcu_io.h"

// LCD, 8080 8-bit bus: data on PE7-PE14 (bit 0 on PE7), control on PB10-PB13, RD held high.
// WR is the write strobe (low), RS/DC selects command (low) or data (high)
#define LCD_DATA_PORT		GPIOE
#define LCD_DATA_SHIFT		7u
#define LCD_DATA_MASK		((uint16_t)(0xFFu << LCD_DATA_SHIFT))
#define LCD_WR_PORT		GPIOB
#define LCD_WR_BIT		MCU_PIN(13)
#define PIN_LCD_WR		LCD_WR_PORT, LCD_WR_BIT
#define PIN_LCD_RS		GPIOB, MCU_PIN(10)	// D/C: high = data
#define PIN_LCD_RESET		GPIOB, MCU_PIN(11)
#define PIN_LCD_CS		GPIOB, MCU_PIN(12)
#define PIN_LCD_RD		GPIOE, MCU_PIN(15)
// The keypad matrix drives the same eight lines as the LCD data bus, low one row at a time; the display driver leaves
// PE7-PE14 as inputs between frames so the scanner can drive them (input_d878uvii.c)
#define PIN_KEY_ROW_PORT	GPIOE
#define KEY_ROW_SHIFT		7u
#define KEY_ROW_MASK		((uint16_t)(0xFFu << KEY_ROW_SHIFT))

// SPI NAND, bit-banged: the clock is PB14 and the data out PB15
#define PIN_NAND_CS		GPIOB, MCU_PIN(8)
#define PIN_NAND_CLK		GPIOB, MCU_PIN(14)
#define PIN_NAND_MOSI		GPIOB, MCU_PIN(15)
#define PIN_NAND_MISO		GPIOA, MCU_PIN(15)

// The AT1846S RF transceiver's 3-wire bus: clock, bidirectional data, enable (low = selected)
#define PIN_RF_SCLK		GPIOB, MCU_PIN(3)
#define PIN_RF_SDIO		GPIOB, MCU_PIN(4)
#define PIN_RF_SEN		GPIOB, MCU_PIN(5)

// SCT3258 host port interface: data PD8-PD15, strobes and handshake on PD2-PD6, the supply enables, the reset and the
// mode strap. PD1, PD7 and PC7 are the baseband's wake, restart and sleep lines, held low (the host port boots it here)
#define HPI_DATA_PORT		GPIOD
#define HPI_DATA_SHIFT		8u
#define PIN_HPI_CS		GPIOD, MCU_PIN(2)
#define PIN_HPI_WR		GPIOD, MCU_PIN(3)
#define PIN_HPI_RD		GPIOD, MCU_PIN(4)
#define PIN_HPI_HOBI		GPIOD, MCU_PIN(5)	// input: low while the baseband has a word for the host
#define PIN_HPI_RESET		GPIOD, MCU_PIN(6)	// RSTN, active low
#define PIN_BB_WAKE		GPIOD, MCU_PIN(1)
#define PIN_BB_RESTART		GPIOD, MCU_PIN(7)
#define PIN_BB_SLEEP		GPIOC, MCU_PIN(7)
#define PIN_SCT_ENABLE		GPIOA, MCU_PIN(8)	// the modem's supply, high = on
#define PIN_SCT_PC6		GPIOC, MCU_PIN(6)	// high through the reset sequence
#define PIN_SCT_PIO1		GPIOC, MCU_PIN(12)	// PIO1, the boot mode strap: low selects the host port boot

// Bit-banged I2C: the broadcast FM receiver (RDA5802N, 0x10) and the accelerometer (MMA8653FC, 0x1D, the man-down
// feature). PB6 is the data line, switched between output and input with pull-up, and PB7 the clock, always driven
#define PIN_I2C_SDA		GPIOB, MCU_PIN(6)
#define PIN_I2C_SCL		GPIOB, MCU_PIN(7)
#define PIN_ACCEL_IRQ		GPIOA, MCU_PIN(9)	// the accelerometer's interrupt (EXTI9)

// Serial ports: GPS (USART1, 9600, powered from the AT1846S's GPIO2), Bluetooth module (UART3, 115200)
#define PIN_GPS_TX		GPIOA, MCU_PIN(2)
#define PIN_GPS_RX		GPIOA, MCU_PIN(3)
#define PIN_BT_TX		GPIOC, MCU_PIN(10)
#define PIN_BT_RX		GPIOC, MCU_PIN(11)
#define BT_TX_AF		8u
#define BT_RX_AF		8u
#define PIN_BT_POWER		GPIOA, MCU_PIN(1)	// high = the Bluetooth module powered

// The microphone: a plain microphone and PTT, no serial keypad. PA10 is the PTT line (low = pressed, a pull-up holds
// it high). PA7 enables the speaker amplifier (high = on) and PE0 routes the baseband's audio to it (high = codec out)
#define PIN_PTT			GPIOA, MCU_PIN(10)
#define PIN_SPK_AMP		GPIOA, MCU_PIN(7)
#define PIN_AUDIO_ROUTE		GPIOE, MCU_PIN(0)

// Power: the hold output (high = stay on), the knob's off-position signal (input pull-up, high = the knob is off) and
// the USB pull-up
#define PIN_POWER_HOLD		GPIOC, MCU_PIN(3)
#define PIN_POWER_KNOB_OFF	GPIOA, MCU_PIN(0)
#define PIN_USB_PULLUP		GPIOE, MCU_PIN(2)

// Keys: an 8x3 matrix (rows PE7-PE14 driven low one at a time, columns PC5/PB1/PB2 read high), two side keys and the
// top key on pins of their own, the encoder. PF3 is the third key below the display: it shorts the third column to
// ground, so it reads on PB2 with every row high (input_d878uvii.c). PA14 and PA13 are the debug clock and data pins,
// which this board uses as keys and as PF2; the SWJ port is off from the first instruction (board_early_init)
#define PIN_KEY_COL0		GPIOC, MCU_PIN(5)
#define PIN_KEY_COL1		GPIOB, MCU_PIN(1)
#define PIN_KEY_COL2		GPIOB, MCU_PIN(2)	// also PF3, with every row high
#define PIN_KEY_PF1		GPIOE, MCU_PIN(1)
#define PIN_KEY_PF2		GPIOA, MCU_PIN(14)
#define PIN_KEY_PF3		GPIOB, MCU_PIN(2)
#define PIN_ENC_A		GPIOC, MCU_PIN(8)
#define PIN_ENC_B		GPIOC, MCU_PIN(9)

// Analog inputs: the battery (a 4:1 divider, full scale 13.2 V) and the volume knob
#define PIN_BATTERY		GPIOC, MCU_PIN(1)
#define ADC_BATTERY		11u
#define PIN_VOL			GPIOC, MCU_PIN(2)
#define ADC_VOL			12u

// The three front-panel LEDs, on their own pins
#define PIN_LED_GREEN		GPIOE, MCU_PIN(3)
#define PIN_LED_BLUE		GPIOE, MCU_PIN(4)
#define PIN_LED_RED		GPIOE, MCU_PIN(5)

// The LCD backlight: TIMER7 channel 1's complementary output on PB0 (power_d878uvii.c)
#define PIN_BACKLIGHT		GPIOB, MCU_PIN(0)

// The PA: two gates the transmitter closes, the drive DAC, the reference oscillator's trim DAC, the receive front
// end's tune PWM, the burst line from the baseband and the tone/beep line into the RF chip
#define PIN_TX_ENABLE		GPIOC, MCU_PIN(4)	// the PA's supply, high = on
#define PIN_PA_ENABLE		GPIOE, MCU_PIN(6)	// the PA's bias, high = on
#define PIN_PA_DAC		GPIOA, MCU_PIN(4)	// DAC0: the transmitter's drive level
#define PIN_REF_DAC		GPIOA, MCU_PIN(5)	// DAC1: the reference oscillator's trim
#define PIN_RX_TUNE		GPIOA, MCU_PIN(6)	// TIMER2 channel 0: the receive front end's tune
#define PIN_DMR_TX_BURST	GPIOD, MCU_PIN(0)	// high while the baseband has a slot on air (EXTI0)
#define PIN_TONE		GPIOB, MCU_PIN(9)	// the beeper and the DTMF tones, TIMER3 channel 3

#endif
