/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CAMELLIA_CAMERA_PROBE_H
#define CAMELLIA_CAMERA_PROBE_H

int camellia_camera_start(void);
int camellia_camera_frame(void *frame);
void camellia_camera_stop(void);

#endif
