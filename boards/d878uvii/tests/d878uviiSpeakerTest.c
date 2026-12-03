// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D878UVII's two speaker lines (boards/d878uvii/speaker_lines.h) against the levels the radio needs: the
// amplifier stays up while the radio is on and the volume is not zero, and the route follows the sound
// (docs/spec/hardware-d878uvii.md 8)
#include <stdio.h>
#include "speaker_lines.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	// Nothing to play, volume up: the amplifier is up and the route down, so the codec's hiss stays off the speaker
	d878uvii_speaker_lines_t l = d878uvii_speaker_lines(true, false, false, false);
	CHECK(l.amp);
	CHECK(!l.route);

	// Each source routes by itself: the channel's receive audio, the broadcast tuner, the beeper
	CHECK(d878uvii_speaker_lines(true, true, false, false).route);
	CHECK(d878uvii_speaker_lines(true, false, true, false).route);
	CHECK(d878uvii_speaker_lines(true, false, false, true).route);

	// Any source off with another on leaves the route up: the sources are ORed, so the later call of one never clears
	// another's pins
	CHECK(d878uvii_speaker_lines(true, true, true, false).route);
	CHECK(d878uvii_speaker_lines(true, false, true, true).route);
	CHECK(d878uvii_speaker_lines(true, true, false, true).route);
	CHECK(d878uvii_speaker_lines(true, true, true, true).route);

	// The beep's own case, which was the bug: the amplifier is up with the volume up however briefly the tone lasts, so
	// a 25 ms key beep is not swallowed while the HM8872 switches on
	l = d878uvii_speaker_lines(true, false, false, true);
	CHECK(l.amp);
	CHECK(l.route);

	// Volume 0: the amplifier's enable is down, as the vendor clears it, and the route goes with it (no sound to play)
	l = d878uvii_speaker_lines(false, true, true, true);
	CHECK(!l.amp);
	CHECK(l.route);		// the route still follows the sources: the enable is what mutes, not the route

	if (failures != 0)
		printf("%d failure(s)\n", failures);
	return failures != 0;
}
