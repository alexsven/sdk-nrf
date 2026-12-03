#
# Copyright (c) 2026 Nordic Semiconductor ASA
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
#

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_wifi_audio_input)

if(CONFIG_NRF_AUDIO_TEST_NRK_RADIO)
  target_sources(app PRIVATE src/nrk.c)
  generate_inc_file_for_target(app
    ${ZEPHYR_NRF_MODULE_DIR}/applications/nrf_audio/src/modules/nrk_prompts/stations.lc3.bin
    ${ZEPHYR_BINARY_DIR}/include/generated/nrk_station_prompts.inc
  )
else()
  target_sources(app PRIVATE src/main.c)
endif()
target_include_directories(app PRIVATE
  ${ZEPHYR_NRF_MODULE_DIR}/applications/nrf_audio/src/modules
  ${ZEPHYR_NRF_MODULE_DIR}/include
)
