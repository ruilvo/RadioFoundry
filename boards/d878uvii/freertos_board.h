// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/gd32f30x/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

#include "config.h"

#if CONFIG_DMR
// The RTOS heap holds every task stack and queue, and main RAM (96 KB, no CCM) is this radio's limit with DMR on.
// The radio and host tasks' stacks are sized in board.mk; this is another board on this platform's figure until
// this radio's own stack-check run says otherwise
#define configTOTAL_HEAP_SIZE	(22 * 1024)
#endif

#endif
