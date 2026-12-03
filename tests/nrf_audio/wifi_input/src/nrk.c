/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <zephyr/ztest.h>
#include <zephyr/fff.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>

DEFINE_FFF_GLOBALS;
FAKE_VALUE_FUNC(int64_t, radio_uptime);
FAKE_VALUE_FUNC(int, radio_getaddrinfo, const char *, const char *,
		const struct zsock_addrinfo *, struct zsock_addrinfo **);
FAKE_VOID_FUNC(radio_freeaddrinfo, struct zsock_addrinfo *);
FAKE_VALUE_FUNC(int, radio_socket, int, int, int);
FAKE_VALUE_FUNC(int, radio_setsockopt, int, int, int, const void *, socklen_t);
FAKE_VALUE_FUNC(int, radio_connect, int, const struct sockaddr *, socklen_t);
FAKE_VALUE_FUNC(ssize_t, radio_send, int, const void *, size_t, int);
FAKE_VALUE_FUNC(ssize_t, radio_recv, int, void *, size_t, int);
FAKE_VALUE_FUNC(int, radio_close, int);
FAKE_VALUE_FUNC(struct net_if *, radio_wifi_iface);
FAKE_VALUE_FUNC(int, radio_iface_down, struct net_if *);
FAKE_VALUE_FUNC(int, radio_iface_up, struct net_if *);

#define k_uptime_get radio_uptime
#define zsock_getaddrinfo radio_getaddrinfo
#define zsock_freeaddrinfo radio_freeaddrinfo
#define zsock_socket radio_socket
#define zsock_setsockopt radio_setsockopt
#define zsock_connect radio_connect
#define zsock_send radio_send
#define zsock_recv radio_recv
#define zsock_close radio_close
#define net_if_get_first_wifi radio_wifi_iface
#define net_if_down radio_iface_down
#define net_if_up radio_iface_up
#define CONFIG_BT_BAP_BROADCAST_SOURCE 1
#include "audio_nrk_radio.c"

K_MSGQ_DEFINE(test_queue, sizeof(struct net_buf *), 4, sizeof(void *));
NET_BUF_POOL_FIXED_DEFINE(occupied_queue_pool, 4, 1, 0, NULL);
static struct net_if test_iface;

static int resolve_radio(const char *host, const char *service,
			 const struct zsock_addrinfo *hints, struct zsock_addrinfo **result)
{
	static struct sockaddr_in address = {.sin_family = AF_INET};
	static struct zsock_addrinfo info = {
		.ai_family = AF_INET,
		.ai_socktype = SOCK_STREAM,
		.ai_protocol = IPPROTO_TCP,
		.ai_addr = (struct sockaddr *)&address,
		.ai_addrlen = sizeof(address),
	};

	ARG_UNUSED(host);
	ARG_UNUSED(service);
	ARG_UNUSED(hints);
	*result = &info;
	return 0;
}

static ssize_t send_request(int sock, const void *data, size_t length, int flags)
{
	ARG_UNUSED(sock);
	ARG_UNUSED(data);
	ARG_UNUSED(flags);
	return length;
}

static ssize_t receive_timeout(int sock, void *data, size_t length, int flags)
{
	ARG_UNUSED(sock);
	ARG_UNUSED(flags);
	if (radio_recv_fake.call_count == 1) {
		const char headers[] = "HTTP/1.0 200 OK\r\n\r\n";

		zassert_true(length >= sizeof(headers) - 1);
		memcpy(data, headers, sizeof(headers) - 1);
		return sizeof(headers) - 1;
	}

	radio_uptime_fake.return_val += 2000;
	errno = radio_recv_fake.call_count % 2 ? EINTR : EAGAIN;
	return -1;
}

static ssize_t receive_audio_then_timeout(int sock, void *data, size_t length, int flags)
{
	if (radio_recv_fake.call_count == 2) {
		/* Eight silent MPEG-1 Layer III frames, 48 kHz at 192 kbit/s. */
		uint8_t *bytes = data;
		const size_t frame_bytes = 576;

		zassert_true(length >= 8 * frame_bytes);
		memset(bytes, 0, 8 * frame_bytes);
		for (size_t i = 0; i < 8; i++) {
			bytes[i * frame_bytes] = 0xff;
			bytes[i * frame_bytes + 1] = 0xfb;
			bytes[i * frame_bytes + 2] = 0xb4;
		}
		radio_uptime_fake.return_val += 2000;
		return 8 * frame_bytes;
	}
	return receive_timeout(sock, data, length, flags);
}

static ssize_t receive_station_change(int sock, void *data, size_t length, int flags)
{
	if (radio_recv_fake.call_count > 1) {
		zassert_ok(audio_nrk_radio_station_step(1));
	}
	return receive_timeout(sock, data, length, flags);
}

static void reset_test(void *fixture)
{
	ARG_UNUSED(fixture);
	RESET_FAKE(radio_uptime);
	RESET_FAKE(radio_getaddrinfo);
	RESET_FAKE(radio_freeaddrinfo);
	RESET_FAKE(radio_socket);
	RESET_FAKE(radio_setsockopt);
	RESET_FAKE(radio_connect);
	RESET_FAKE(radio_send);
	RESET_FAKE(radio_recv);
	RESET_FAKE(radio_close);
	RESET_FAKE(radio_wifi_iface);
	RESET_FAKE(radio_iface_down);
	RESET_FAKE(radio_iface_up);
	FFF_RESET_HISTORY();
	radio_getaddrinfo_fake.custom_fake = resolve_radio;
	radio_socket_fake.return_val = 11;
	radio_send_fake.custom_fake = send_request;
	radio_recv_fake.custom_fake = receive_timeout;
	radio_wifi_iface_fake.return_val = &test_iface;
	audio_nrk_radio_stop();
	station_index = 5;
	zassert_ok(audio_nrk_radio_start(&test_queue));
	prompt_frame = nrk_station_prompts[stations[station_index].prompt].frames;
	k_sem_reset(&stream_start);
}

ZTEST(nrk_radio, test_previous_next_and_wrap)
{
	zassert_ok(audio_nrk_radio_station_step(-1));
	zassert_equal(strcmp(stations[station_index].name, "NRK P3 Musikk"), 0);
	zassert_ok(audio_nrk_radio_station_step(1));
	zassert_ok(audio_nrk_radio_station_step(1));
	zassert_equal(strcmp(stations[station_index].name, "NRK Nyheter"), 0);

	for (int i = 0; i < 6; i++) {
		zassert_ok(audio_nrk_radio_station_step(1));
	}
	zassert_equal(strcmp(stations[station_index].name, "NRK Sport"), 0);
	zassert_ok(audio_nrk_radio_station_step(1));
	zassert_equal(strcmp(stations[station_index].name, "NRK P1"), 0);
	zassert_ok(audio_nrk_radio_station_step(-1));
	zassert_equal(strcmp(stations[station_index].name, "NRK Sport"), 0);
}

ZTEST(nrk_radio, test_change_discards_old_audio_and_rebuffers)
{
	mp3d_sample_t pcm[2] = {123, -456};
	atomic_val_t old_generation = atomic_get(&stream_generation);

	zassert_ok(append_decoded_samples(pcm, 1, 2, old_generation));
	sample_count = PREFILL_SAMPLES;
	primed = true;
	submit_frame();
	zassert_equal(k_msgq_num_used_get(&test_queue), 1);

	zassert_ok(audio_nrk_radio_station_step(1));
	zassert_true(atomic_get(&radio_active));
	zassert_equal(sample_count, 0);
	zassert_false(primed);
	zassert_equal(k_msgq_num_used_get(&test_queue), 0);
	zassert_equal(append_decoded_samples(pcm, 1, 2, old_generation), -ECANCELED);
	zassert_equal(sample_count, 0);
	zassert_ok(append_decoded_samples(pcm, 1, 2, atomic_get(&stream_generation)));
	prompt_frame = nrk_station_prompts[stations[station_index].prompt].frames;
	submit_frame();

	struct net_buf *frame;

	zassert_ok(k_msgq_get(&test_queue, &frame, K_NO_WAIT));
	for (size_t i = 0; i < frame->len; i++) {
		zassert_equal(frame->data[i], 0);
	}
	net_buf_unref(frame);
}

ZTEST(nrk_radio, test_rapid_changes_and_paused_selection)
{
	atomic_val_t old_generation = atomic_get(&stream_generation);
	mp3d_sample_t pcm[2] = {1, 2};

	zassert_ok(audio_nrk_radio_station_step(1));
	zassert_ok(audio_nrk_radio_station_step(-1));
	zassert_equal(strcmp(stations[station_index].name, "NRK mP3"), 0);
	zassert_equal(append_decoded_samples(pcm, 1, 2, old_generation), -ECANCELED);

	audio_nrk_radio_stop();
	zassert_ok(audio_nrk_radio_station_step(-1));
	zassert_false(atomic_get(&radio_active));
	zassert_ok(audio_nrk_radio_start(&test_queue));
	zassert_equal(strcmp(stations[station_index].name, "NRK P3 Musikk"), 0);
	zassert_equal(append_decoded_samples(pcm, 1, 2, old_generation), -ECANCELED);
	zassert_ok(append_decoded_samples(pcm, 1, 2, atomic_get(&stream_generation)));
}

ZTEST(nrk_radio, test_invalid_direction_leaves_stream_unchanged)
{
	atomic_val_t generation = atomic_get(&stream_generation);
	mp3d_sample_t pcm[2] = {1, 2};

	zassert_ok(append_decoded_samples(pcm, 1, 2, generation));
	zassert_equal(audio_nrk_radio_station_step(0), -EINVAL);
	zassert_equal(audio_nrk_radio_station_step(2), -EINVAL);
	zassert_true(stream_current(generation));
	zassert_equal(sample_count, 1);
	zassert_equal(strcmp(stations[station_index].name, "NRK mP3"), 0);
}

ZTEST(nrk_radio, test_all_announcements_are_stereo_lc3_then_resume_pcm)
{
	for (size_t station = 0; station < ARRAY_SIZE(stations); station++) {
		station_index = station;
		zassert_ok(audio_nrk_radio_start(&test_queue));
		sample_count = PREFILL_SAMPLES;
		const size_t prompt = stations[station].prompt;
		const size_t frames = nrk_station_prompts[prompt].frames;

		zassert_true(frames > 0);
		zassert_true(nrk_station_prompts[prompt].offset +
			     frames * NRK_PROMPT_FRAME_BYTES <= sizeof(station_prompt_data));
		for (size_t i = 0; i < frames; i++) {
			submit_frame();
			struct net_buf *frame;

			zassert_ok(k_msgq_get(&test_queue, &frame, K_NO_WAIT));
			struct audio_metadata *meta = net_buf_user_data(frame);
			const uint8_t *expected = station_prompt_data +
				nrk_station_prompts[prompt].offset + i * NRK_PROMPT_FRAME_BYTES;

			zassert_equal(meta->data_coding, LC3);
			zassert_equal(meta->sample_rate_hz, 48000);
			zassert_equal(meta->data_len_us, 10000);
			zassert_equal(meta->bitrate_bps, 96000);
			zassert_equal(meta->bytes_per_location, 120);
			zassert_equal(meta->locations,
				      BT_AUDIO_LOCATION_FRONT_LEFT | BT_AUDIO_LOCATION_FRONT_RIGHT);
			zassert_false(meta->interleaved);
			zassert_equal(frame->len, 240);
			zassert_mem_equal(frame->data, expected, 120);
			zassert_mem_equal(frame->data + 120, expected, 120);
			zassert_equal(sample_count, PREFILL_SAMPLES);
			net_buf_unref(frame);
		}

		submit_frame();
		struct net_buf *frame;

		zassert_ok(k_msgq_get(&test_queue, &frame, K_NO_WAIT));
		struct audio_metadata *meta = net_buf_user_data(frame);

		zassert_equal(meta->data_coding, PCM);
		zassert_equal(frame->len, 1920);
		zassert_equal(sample_count, PREFILL_SAMPLES - FRAME_SAMPLES);
		net_buf_unref(frame);
	}
}

ZTEST(nrk_radio, test_announcement_queue_full_and_rapid_selection)
{
	zassert_ok(audio_nrk_radio_station_step(1));
	for (int i = 0; i < 4; i++) {
		struct net_buf *occupied = net_buf_alloc(&occupied_queue_pool, K_NO_WAIT);

		zassert_not_null(occupied);
		zassert_ok(k_msgq_put(&test_queue, &occupied, K_NO_WAIT));
	}
	submit_frame();
	zassert_equal(prompt_frame, 0);

	zassert_ok(audio_nrk_radio_station_step(1));
	zassert_equal(prompt_frame, 0);
	zassert_equal(k_msgq_num_used_get(&test_queue), 0);
	submit_frame();
	struct net_buf *frame;

	zassert_ok(k_msgq_get(&test_queue, &frame, K_NO_WAIT));
	const size_t prompt = stations[station_index].prompt;

	zassert_mem_equal(frame->data, station_prompt_data + nrk_station_prompts[prompt].offset,
			  NRK_PROMPT_FRAME_BYTES);
	net_buf_unref(frame);

	audio_nrk_radio_stop();
	submit_frame();
	zassert_equal(k_msgq_num_used_get(&test_queue), 0);
	zassert_ok(audio_nrk_radio_station_step(-1));
	zassert_ok(audio_nrk_radio_start(&test_queue));
	zassert_equal(prompt_frame, 0);
}

ZTEST(nrk_radio, test_stalled_socket_reconnects_without_leaking_socket)
{
	int64_t last_progress = 0;

	for (int i = 0; i < 3; i++) {
		RESET_FAKE(radio_recv);
		radio_recv_fake.custom_fake = receive_timeout;
		zassert_equal(decode_stream(station_index, atomic_get(&stream_generation),
					    &last_progress), -ETIMEDOUT);
		zassert_equal(radio_recv_fake.call_count, 6);
		zassert_equal(radio_close_fake.call_count, i + 1);
		zassert_equal(radio_freeaddrinfo_fake.call_count, i + 1);
	}
	zassert_equal(last_progress, 0);
	zassert_true(atomic_get(&radio_active));
}

ZTEST(nrk_radio, test_decoded_audio_refreshes_progress_before_stall)
{
	int64_t last_progress = 0;

	radio_recv_fake.custom_fake = receive_audio_then_timeout;
	zassert_equal(decode_stream(station_index, atomic_get(&stream_generation), &last_progress),
		      -ETIMEDOUT);
	zassert_equal(last_progress, 2000);
	zassert_true(sample_count > 0);
	zassert_equal(radio_uptime_fake.return_val - last_progress, STREAM_STALL_MS);
	zassert_equal(radio_close_fake.call_count, 1);
}

ZTEST(nrk_radio, test_station_change_cancels_stalled_receive)
{
	int64_t last_progress = 0;

	radio_recv_fake.custom_fake = receive_station_change;
	zassert_equal(decode_stream(station_index, atomic_get(&stream_generation), &last_progress),
		      -ECANCELED);
	zassert_equal(radio_recv_fake.call_count, 2);
	zassert_equal(radio_close_fake.call_count, 1);
	zassert_equal(radio_iface_down_fake.call_count, 0);
}

ZTEST(nrk_radio, test_stalled_network_recovers_only_after_deadline)
{
	int64_t last_progress = 0;

	radio_uptime_fake.return_val = NETWORK_RECOVERY_MS - 1;
	recover_network(&last_progress);
	zassert_equal(radio_iface_down_fake.call_count, 0);
	radio_uptime_fake.return_val++;
	recover_network(&last_progress);
	zassert_equal(radio_iface_down_fake.call_count, 1);
	zassert_equal(radio_iface_up_fake.call_count, 1);
	zassert_equal(radio_iface_down_fake.arg0_val, &test_iface);
	zassert_true(atomic_get(&radio_active));

	radio_uptime_fake.return_val += NETWORK_RECOVERY_MS - 1;
	recover_network(&last_progress);
	zassert_equal(radio_iface_down_fake.call_count, 1);
	radio_uptime_fake.return_val++;
	recover_network(&last_progress);
	zassert_equal(radio_iface_down_fake.call_count, 2);
	zassert_equal(radio_iface_up_fake.call_count, 2);
}

ZTEST(nrk_radio, test_audio_progress_prevents_network_restart)
{
	int64_t last_progress = 0;

	for (int i = 0; i < 120; i++) {
		radio_uptime_fake.return_val += 30000;
		last_progress = radio_uptime_fake.return_val;
		recover_network(&last_progress);
	}
	zassert_equal(radio_iface_down_fake.call_count, 0);
	zassert_equal(radio_iface_up_fake.call_count, 0);
}

ZTEST(nrk_radio, test_network_recovery_errors_are_rate_limited_and_retried)
{
	int64_t last_progress = 0;

	radio_iface_down_fake.return_val = -EIO;
	radio_uptime_fake.return_val = NETWORK_RECOVERY_MS;
	recover_network(&last_progress);
	zassert_equal(radio_iface_down_fake.call_count, 1);
	zassert_equal(radio_iface_up_fake.call_count, 0);
	recover_network(&last_progress);
	zassert_equal(radio_iface_down_fake.call_count, 1);

	radio_iface_down_fake.return_val = -EALREADY;
	radio_iface_up_fake.return_val = -EIO;
	radio_uptime_fake.return_val += NETWORK_RECOVERY_MS;
	recover_network(&last_progress);
	zassert_equal(radio_iface_up_fake.call_count, 1);
	recover_network(&last_progress);
	zassert_equal(radio_iface_up_fake.call_count, 1);

	radio_iface_up_fake.return_val = 0;
	radio_uptime_fake.return_val += NETWORK_RECOVERY_MS;
	recover_network(&last_progress);
	zassert_equal(radio_iface_up_fake.call_count, 2);
}

ZTEST_SUITE(nrk_radio, NULL, NULL, reset_test, NULL, NULL);
