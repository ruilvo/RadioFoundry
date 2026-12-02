# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AnyTone AT-D878UVII Plus, GD32F303VGT6: GD32F303 + SCT3258 DMR baseband + AT1846S RF transceiver + ST7735S 160x128
# on an 8080 bus + 256 MB SPI NAND. The Plus model adds Bluetooth and APRS on a daughterboard, the other models of the
# family are other radios (docs/spec/hardware-d878uvii.md)
PLATFORM   := gd32f30x
MCU        := gd32f303
# The image starts where the vendor bootloader starts the application
APP_BASE   := 0x08004000
# Bench knobs
d878uvii_DEFS ?=
MCU_DEFS   += $(d878uvii_DEFS)
# board_t .name
BOARD_T_NAME := AT-D878UVII
# Task stacks, in words. Sized from another board on this platform's measured chains until this radio's own stack-check
# run; the radio and host chains are the core's, not the board's
MCU_DEFS   += -DUI_TASK_STACK_WORDS=538
MCU_DEFS   += -DSTART_TASK_STACK=720
MCU_DEFS   += -DRADIO_TASK_STACK=646 -DHOSTLINK_TASK_STACK=612
BOARD_DIRS := boards/d878uvii drivers/display/st7735 drivers/flash/spi_nand drivers/input/quadrature \
              drivers/input/bt_at drivers/audio/sample_tap drivers/modem/sct drivers/rf/rfbus \
              drivers/rf/at1846s drivers/rf/subaudio drivers/gps/nmea_line drivers/gps/gps_rx platform/gd32f30x/gps_uart \
              drivers/bcast/rda5807m drivers/bus/i2c_gpio
# The core's storage on the NAND, with CONFIG_NAND_STORAGE
BOARD_NAND_DIRS := drivers/flash/nand_sectors drivers/flash/nand_blocks
# The 160x128 panel in 16 colors (display_d878uvii.c): the 4 bpp frame buffer is 10240 B and 128 rows
MCU_DEFS   += -DGFX_INDEXED=1 -DGFX_FB_BYTES=10240u -DGFX_MAX_ROWS=128u
# Hardware traits (hal/hal_traits.h): the SCT3258 is a packet modem that plays the voice itself, and the board has no
# PCM path of its own. One volume knob (a potentiometer on an ADC channel), no temperature sensor
BOARD_PACKET_MODEM := y
BOARD_NO_PCM := y
