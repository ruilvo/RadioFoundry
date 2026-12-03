# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# AT-D878UVII Plus feature defaults (config/features.mk lists them all). Bring-up state: the bring-up records.
# RAM is the limit: 96 KB, no CCM
# DMR runs through the SCT3258 baseband, which carries its own vocoder and plays the voice to the codec itself
# (CAP_MODEM_VOICE). Its driver is drivers/modem/sct; the RF side is radio_d878uvii.c over the AT1846S
CONFIG_DMR ?= y
# What needs the voice frames on the MCU is not written (below); with DMR on, what needs RAM this radio doesn't have
# is off: the USB network adapter and the IP gateway behind it, zone sharing, Tier III trunking
CONFIG_HOTSPOT ?= n
CONFIG_SFR ?= n
CONFIG_DMR_PRIVACY ?= n
# The MCU has no PCM path to the speaker or from the microphone: the baseband plays and encodes the DMR voice. FM
# receive audio and the microphone go through the codec to the amplifier without the MCU, and so does the tone the
# MCU generates on PB9 (tone_d878uvii.c)
BOARD_NO_PCM := y
# The AIR mode samples a receiver's demodulator into the MCU. On this radio the audio path is the codec's, wired to
# the amplifier and the baseband, and no demodulated audio reaches an MCU pin, so no air-framed mode is on (below)
CONFIG_AIR_RAW ?= n
# P25 and NXDN need that same sample path for the soft modem, so neither is written here
CONFIG_P25 ?= n
CONFIG_P25_TRUNK ?= n
CONFIG_NXDN ?= n
CONFIG_NXDN_SCRAMBLER ?= n
CONFIG_SATELLITE_TLE ?= n
CONFIG_SIG_TONES ?= n
ifeq ($(CONFIG_DMR),y)
CONFIG_USB_NETWORK ?= n
CONFIG_ZONE_SHARE ?= n
CONFIG_DMR_TRUNK ?= n
endif
# 160x128 like the other 160x128 radios
CONFIG_FONT_XL ?= n
# The core's storage in RadioFoundry's own NAND block range
CONFIG_NAND_STORAGE ?= y
# PTT and keys from the Bluetooth module on UART4 (PC10 / PC11), on the UVII Plus's daughterboard. Found by asking it
# at start, so a radio without the module only shows it absent
CONFIG_BT_PTT ?= y
# Broadcast FM receive runs the RDA5802N on the I2C bus (PB6/PB7)
CONFIG_BCAST_FM ?= y
# APRS on the UVII Plus arrives from the APRS daughterboard's own FSK receiver as KISS on UART3, not as audio; that
# glue is not written yet (MAXIMAL_SKIP keeps the audio-tap implementation out of the builds)
CONFIG_APRS_RX ?= n
CONFIG_NET_USRP ?= n
# One receiver (one AT1846S), which is what the core's dual watch is for: channel B is a re-tune, not a second receiver.
# On with CONFIG_SCAN, as on the family's other single-receiver boards; it costs about 4.7 KB of RAM and fits (93 % of
# the 96 KB)
CONFIG_DUAL_WATCH ?= y
# VOX needs the microphone's level on an MCU input: the microphone goes to the codec, which the baseband reads
CONFIG_VOX ?= n
# FM transmit's own tones (the 1750 Hz burst, the roger beep, a chain's tones, a Morse ID) are the MCU's tone generator
# on PB9, the path DTMF and AFSK already use, not the RF chip's tone registers: same generator, same measured amplitude
# (duty 90 gives 2.0 kHz peak, full scale 2.75 kHz), so the deviation is inside the path's ceiling by construction
CONFIG_FM_TX_TONES ?= y
# What the radio's hardware can't do, one switch per line with the reason (tools/boards.py checks there is one;
# docs/build-config.md, "Unsupported, not written, unconfirmed")
BOARD_UNSUPPORTED += FONT_XL	# the 160x128 panel is too small for the large font (it is for 240 px and wider)
BOARD_UNSUPPORTED += VIBRATE	# no vibration motor
BOARD_UNSUPPORTED += AM_RX	# the broadcast receiver is an RDA5802N, FM only (the RDA5807's AM is not on this board)
BOARD_UNSUPPORTED += P25	# needs the soft modem on a receive sample path (above)
BOARD_UNSUPPORTED += NXDN	# needs the soft modem on a receive sample path (above)
# Left out of tools/ci.sh's maximal configuration: what doesn't fit the RAM with DMR on
MAXIMAL_SKIP := USB_NETWORK NET_PPP DMR_IP_GATEWAY NET_TCP NET_KISS NET_HTTP NET_HTTP_GZIP NET_WEBCTL NET_RIGCTL \
	NET_APRSIS MDNS TFTP TFTP_IDDB SNMP DMR_CONTROL_STATION ZONE_SHARE APRS_RX APRS_IGATE DMR_TRUNK DMR_TRUNK_TX \
	DMR_TRUNK_SUPL DMR_TRUNK_GW P25_TRUNK SATELLITE_TLE SIG_TONES VOICE_CAPTURE
MAXIMAL_VARS := CONFIG_SATELLITE_TLE=n CONFIG_SIG_TONES=n
# What the hardware can do but this radio's driver or glue doesn't yet
BOARD_NOT_WRITTEN += HOTSPOT	# needs the voice frames on the MCU: the baseband's frame bypass isn't written
BOARD_NOT_WRITTEN += HOTSPOT_SPLIT	# needs the hotspot (above)
BOARD_NOT_WRITTEN += SFR	# needs the voice frames on the MCU (above)
BOARD_NOT_WRITTEN += SFR_DUALPATH_RX	# needs SFR (above)
BOARD_NOT_WRITTEN += SFR_CWID	# needs SFR (above)
BOARD_NOT_WRITTEN += DMR_PRIVACY	# scrambles the voice frames on the MCU (above)
BOARD_NOT_WRITTEN += AUDIO_PROBE	# the probe taps an audio chip's PCM path; the voice stays in the baseband here
BOARD_NOT_WRITTEN += NET_USRP	# needs an audio tap (PCM both ways)
BOARD_NOT_WRITTEN += VOX	# needs the microphone's level on an MCU input (above)
BOARD_NOT_WRITTEN += APRS	# on the Plus the frames come from the daughterboard as KISS on UART3 (above)
BOARD_REQUIRED := FM
