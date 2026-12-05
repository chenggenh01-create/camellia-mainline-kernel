/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CAMELLIA_RECEIVER_PROBE_H
#define CAMELLIA_RECEIVER_PROBE_H

#include <linux/types.h>

#define CAMELLIA_RAW_WIDTH	4000
#define CAMELLIA_RAW_HEIGHT	3000
#define CAMELLIA_RAW_STRIDE	5008
#define CAMELLIA_RAW_SIZE	(CAMELLIA_RAW_STRIDE * CAMELLIA_RAW_HEIGHT)

int camellia_receiver_start(bool diagnostics);
int camellia_receiver_wait(void);
int camellia_receiver_finish(void *frame);
void camellia_receiver_stop(void);

#endif
