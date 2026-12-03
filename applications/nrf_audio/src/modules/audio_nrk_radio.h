/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef AUDIO_NRK_RADIO_H__
#define AUDIO_NRK_RADIO_H__

#include <zephyr/kernel.h>

int audio_nrk_radio_init(void);
int audio_nrk_radio_start(struct k_msgq *output_queue);
void audio_nrk_radio_stop(void);
/** Select the previous (-1) or next (+1) station, wrapping at either end. */
int audio_nrk_radio_station_step(int direction);

#endif /* AUDIO_NRK_RADIO_H__ */
