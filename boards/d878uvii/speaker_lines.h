// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D878UVII's two speaker lines, as a table-free helper so the host test (tests/d878uviiSpeakerTest.c) can check
// the level every source gets. docs/spec/hardware-d878uvii.md 8 has the wiring and how it was established.
//
// The amplifier's enable is up whenever the radio is on and the volume is not zero: the HM8872's switch-on is set by the
// capacitor on its VBYP pin and takes far longer than a 25 ms key beep, so an amplifier raised for the beep alone
// swallowed it (beeps were only heard with broadcast FM playing, which had the amplifier up already). The vendor's own
// radio-state code leaves the pin set the same way and clears it only at volume 0.
//
// The route follows the sound: the baseband codec's output, and the beeper's tone, which enters the codec's input. With
// nothing to play the route is down, so the codec's own hiss does not reach the speaker.
#ifndef D878UVII_SPEAKER_LINES_H
#define D878UVII_SPEAKER_LINES_H

#include <stdbool.h>

typedef struct {
	bool amp;	// PA7: the HM8872's enable, high = on
	bool route;	// PE0: high = the baseband codec's output reaches the amplifier
} d878uvii_speaker_lines_t;

// amp: the radio is on and the volume is not zero. audio, bcast, beep: the three sources of sound
static inline d878uvii_speaker_lines_t d878uvii_speaker_lines(bool amp, bool audio, bool bcast, bool beep)
{
	return (d878uvii_speaker_lines_t){ .amp = amp, .route = audio || bcast || beep };
}

#endif
