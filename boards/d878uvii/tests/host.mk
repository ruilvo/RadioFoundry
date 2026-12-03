# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# This board's host tests, included by tests/host/Makefile and run from there. HERE is this directory, read while the
# file is included; recipes use $< (the test, first) and $^ instead, which keep the paths they were given
HERE := $(dir $(lastword $(MAKEFILE_LIST)))

# The calibration's arithmetic: the power DAC, the receive front end's tune and the squelch threshold (rf_plan.h). The
# test includes rf_plan.c, so one translation unit carries both
TESTS   += d878uviiRfPlanTest
d878uviiRfPlanTest: $(HERE)d878uviiRfPlanTest.c $(HERE)../rf_plan.c $(HERE)../rf_plan.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $<

# The speaker's two lines: the amplifier's enable and the route (speaker_lines.h)
TESTS   += d878uviiSpeakerTest
d878uviiSpeakerTest: $(HERE)d878uviiSpeakerTest.c $(HERE)../speaker_lines.h
	$(CC) $(CFLAGS) -I$(dir $<).. -Wshadow -o $@ $(filter %.c,$^)

run-boards:: d878uviiRfPlanTest
	./d878uviiRfPlanTest
