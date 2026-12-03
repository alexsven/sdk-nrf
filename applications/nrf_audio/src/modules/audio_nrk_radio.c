/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include "audio_nrk_radio.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <audio_defines.h>
#include <zephyr/bluetooth/audio/audio.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/socket.h>
#include <zephyr/net_buf.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>

#include "nrk_prompts/nrk_station_prompts.h"

#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "minimp3/minimp3.h"

LOG_MODULE_REGISTER(audio_nrk_radio, CONFIG_LOG_DEFAULT_LEVEL);

#define NRK_HOST            "lyd.nrk.no"
#define NRK_PATH_PREFIX     "/icecast/mp3/high/s0w7hwn47m/"
#define HTTP_PORT           "80"
#define MAX_HOST_LEN        192
#define MAX_PATH_LEN        512
#define HTTP_HEADER_LEN     2048
#define MP3_BUFFER_LEN      8192
#define MP3_MIN_DECODE_BYTES 4096
#define MAX_REDIRECTS       3
#define FRAME_SAMPLES       480
#define SAMPLE_BYTES        4
#define RING_SAMPLES        48000
#define PREFILL_SAMPLES     36000
#define HTTP_RETRY_SECONDS  3
#define STREAM_STALL_MS     10000
#define NETWORK_RECOVERY_MS 60000

BUILD_ASSERT(CONFIG_NRF_AUDIO_SAMPLE_RATE_HZ == 48000);
BUILD_ASSERT(CONFIG_NRF_AUDIO_BIT_DEPTH_BITS == 16);
BUILD_ASSERT(CONFIG_NRF_AUDIO_INPUT_CHANNELS == 2);
BUILD_ASSERT(CONFIG_NRF_AUDIO_FRAME_DURATION_US == 10000);
BUILD_ASSERT(IS_ENABLED(CONFIG_BT_BAP_BROADCAST_SOURCE));
BUILD_ASSERT(!IS_ENABLED(CONFIG_NRF_AUDIO_STREAM_BIDIRECTIONAL));
BUILD_ASSERT(IS_ENABLED(CONFIG_NET_CONTEXT_RCVTIMEO));
BUILD_ASSERT(IS_ENABLED(CONFIG_NET_CONTEXT_SNDTIMEO));
BUILD_ASSERT(CONFIG_NRF_AUDIO_SAMPLE_RATE_HZ == NRK_PROMPT_SAMPLE_RATE);
BUILD_ASSERT(CONFIG_NRF_AUDIO_FRAME_DURATION_US == NRK_PROMPT_FRAME_US);
BUILD_ASSERT(CONFIG_NRF_AUDIO_BITRATE_BROADCAST_SRC == NRK_PROMPT_BITRATE);

static const uint8_t station_prompt_data[] = {
#include <nrk_station_prompts.inc>
};

BUILD_ASSERT(sizeof(station_prompt_data) == NRK_PROMPT_DATA_BYTES);

NET_BUF_POOL_FIXED_DEFINE(nrk_frame_pool, 4, FRAME_SAMPLES * SAMPLE_BYTES,
			  sizeof(struct audio_metadata), NULL);

K_MUTEX_DEFINE(audio_lock);
K_SEM_DEFINE(stream_start, 0, 1);
K_SEM_DEFINE(playback_start, 0, 1);

static int16_t pcm_ring[RING_SAMPLES][2];
static size_t read_pos;
static size_t sample_count;
static bool primed;
static atomic_t radio_active;
static atomic_t stream_generation;
static struct k_msgq *output_queue;
static size_t prompt_frame;

static const struct {
	const char *name;
	const char *path;
	enum nrk_prompt_id prompt;
} stations[] = {
	{"NRK P1", NRK_PATH_PREFIX "p1", NRK_PROMPT_P1},
	{"NRK P1+", NRK_PATH_PREFIX "p1pluss", NRK_PROMPT_P1_PLUS},
	{"NRK P2", NRK_PATH_PREFIX "p2", NRK_PROMPT_P2},
	{"NRK P3", NRK_PATH_PREFIX "p3", NRK_PROMPT_P3},
	{"NRK P3 Musikk", NRK_PATH_PREFIX "p3musikk", NRK_PROMPT_P3_MUSIKK},
	{"NRK mP3", NRK_PATH_PREFIX "mp3", NRK_PROMPT_MP3},
	{"NRK Nyheter", NRK_PATH_PREFIX "nyheter", NRK_PROMPT_NYHETER},
	{"NRK Radio Super", NRK_PATH_PREFIX "radio_super", NRK_PROMPT_SUPER},
	{"NRK Klassisk", NRK_PATH_PREFIX "klassisk", NRK_PROMPT_KLASSISK},
	{"NRK Sami radio", NRK_PATH_PREFIX "sapmi", NRK_PROMPT_SAPMI},
	{"NRK Jazz", NRK_PATH_PREFIX "jazz", NRK_PROMPT_JAZZ},
	{"NRK Folkemusikk", NRK_PATH_PREFIX "folkemusikk", NRK_PROMPT_FOLKEMUSIKK},
	{"NRK Sport", NRK_PATH_PREFIX "sport", NRK_PROMPT_SPORT},
};

BUILD_ASSERT(ARRAY_SIZE(stations) == NRK_PROMPT_COUNT);

static size_t station_index = 5; /* Start at NRK mP3. */

static bool stream_current(atomic_val_t generation)
{
	return atomic_get(&radio_active) && atomic_get(&stream_generation) == generation;
}

static void reset_buffer(void)
{
	read_pos = 0;
	sample_count = 0;
	primed = false;
}

static void discard_buffered_audio(void)
{
	struct net_buf *frame;

	reset_buffer();
	while (output_queue && k_msgq_get(output_queue, &frame, K_NO_WAIT) == 0) {
		net_buf_unref(frame);
	}
}

static int append_decoded_samples(const mp3d_sample_t *pcm, size_t samples, int channels,
				  atomic_val_t generation)
{
	while (stream_current(generation)) {
		k_mutex_lock(&audio_lock, K_FOREVER);
		if (!stream_current(generation)) {
			k_mutex_unlock(&audio_lock);
			return -ECANCELED;
		}
		if (sample_count + samples <= RING_SAMPLES) {
			for (size_t i = 0; i < samples; i++) {
				size_t pos = (read_pos + sample_count + i) % RING_SAMPLES;
				int16_t left = pcm[i * channels];

				pcm_ring[pos][0] = left;
				pcm_ring[pos][1] = channels == 1 ? left : pcm[i * channels + 1];
			}
			sample_count += samples;
			k_mutex_unlock(&audio_lock);
			return 0;
		}
		k_mutex_unlock(&audio_lock);
		k_sleep(K_MSEC(5));
	}

	return -ECANCELED;
}

static int send_all(int sock, const char *data, size_t length, atomic_val_t generation)
{
	while (length > 0) {
		if (!stream_current(generation)) {
			return -ECANCELED;
		}
		ssize_t sent = zsock_send(sock, data, length, 0);

		if (sent < 0) {
			return -errno;
		}
		if (sent == 0) {
			return -EPIPE;
		}
		data += sent;
		length -= sent;
	}

	return 0;
}

static int connect_http(const char *host, atomic_val_t generation)
{
	if (!stream_current(generation)) {
		return -ECANCELED;
	}

	struct zsock_addrinfo hints = {
		.ai_family = AF_INET,
		.ai_socktype = SOCK_STREAM,
		.ai_protocol = IPPROTO_TCP,
	};
	struct zsock_addrinfo *addresses;
	int ret = zsock_getaddrinfo(host, HTTP_PORT, &hints, &addresses);

	if (ret != 0) {
		if (ret == DNS_EAI_SYSTEM) {
			LOG_WRN("DNS lookup for %s failed: system error %d", host, errno);
		} else {
			LOG_WRN("DNS lookup for %s failed: %d", host, ret);
		}
		return -EHOSTUNREACH;
	}

	int sock = -1;

	for (struct zsock_addrinfo *address = addresses; address; address = address->ai_next) {
		if (!stream_current(generation)) {
			break;
		}
		sock = zsock_socket(address->ai_family, address->ai_socktype,
				    address->ai_protocol);
		if (sock < 0) {
			LOG_ERR("Cannot create radio socket: %d", errno);
			continue;
		}

		struct timeval timeout = {.tv_sec = 2, .tv_usec = 0};

		if (zsock_setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout,
				    sizeof(timeout)) != 0 ||
		    zsock_setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout,
				    sizeof(timeout)) != 0) {
			LOG_ERR("Cannot set radio socket timeout: %d", errno);
			zsock_close(sock);
			sock = -1;
			continue;
		}

		if (zsock_connect(sock, address->ai_addr, address->ai_addrlen) == 0) {
			if (!stream_current(generation)) {
				zsock_close(sock);
				sock = -1;
			}
			break;
		}

		LOG_WRN("Connection to %s failed: %d", host, errno);
		zsock_close(sock);
		sock = -1;
	}

	zsock_freeaddrinfo(addresses);
	if (!stream_current(generation)) {
		if (sock >= 0) {
			zsock_close(sock);
		}
		return -ECANCELED;
	}
	return sock < 0 ? -ECONNREFUSED : sock;
}

static char *find_header(char *headers, const char *name)
{
	size_t name_len = strlen(name);
	char *line = strstr(headers, "\r\n");

	if (!line) {
		return NULL;
	}
	line += 2;

	while (*line && !(line[0] == '\r' && line[1] == '\n')) {
		if (strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
			char *value = line + name_len + 1;

			while (*value == ' ' || *value == '\t') {
				value++;
			}
			return value;
		}

		char *end = strstr(line, "\r\n");

		if (!end) {
			return NULL;
		}
		line = end + 2;
	}

	return NULL;
}

static int follow_redirect(char *location, char *host, size_t host_size,
			   char *path, size_t path_size)
{
	char *authority;
	char *path_start;
	size_t authority_len;

	if (strncmp(location, "http://", 7) == 0) {
		authority = location + 7;
		path_start = strchr(authority, '/');
		authority_len = path_start ? (size_t)(path_start - authority) :
					       strlen(authority);

		char *port = memchr(authority, ':', authority_len);

		if (port && (size_t)(port - authority) + 3 != authority_len) {
			return -EPROTONOSUPPORT;
		}
		if (port) {
			authority_len = port - authority;
		}
		if (authority_len == 0 || authority_len >= host_size) {
			return -EINVAL;
		}
		memcpy(host, authority, authority_len);
		host[authority_len] = '\0';

		const char *redirect_path = path_start ? path_start : "/";
		size_t redirect_path_len = strlen(redirect_path);

		if (redirect_path_len >= path_size) {
			return -ENAMETOOLONG;
		}
		memcpy(path, redirect_path, redirect_path_len + 1);
		return 0;
	}

	if (strncmp(location, "https://", 8) == 0) {
		return -EPROTONOSUPPORT;
	}
	if (location[0] != '/') {
		return -EINVAL;
	}
	if (strlen(location) >= path_size) {
		return -ENAMETOOLONG;
	}
	strcpy(path, location);
	return 0;
}

static int open_radio_stream(int *sock_out, uint8_t *input, size_t *input_len,
			     size_t station, atomic_val_t generation)
{
	char host[MAX_HOST_LEN] = NRK_HOST;
	char path[MAX_PATH_LEN];

	strcpy(path, stations[station].path);

	for (int redirect = 0; redirect <= MAX_REDIRECTS; redirect++) {
		int sock = connect_http(host, generation);

		if (sock < 0) {
			return sock;
		}

		char request[800];
		int request_len = snprintf(request, sizeof(request),
					   "GET %s HTTP/1.0\r\n"
					   "Host: %s\r\n"
					   "User-Agent: nRF-Audio-Radio/1.0\r\n"
					   "Icy-MetaData: 0\r\n"
					   "Connection: close\r\n"
					   "Accept: */*\r\n\r\n",
					   path, host);
		int ret = send_all(sock, request, request_len, generation);

		if (ret) {
			zsock_close(sock);
			return ret;
		}

		char headers[HTTP_HEADER_LEN];
		size_t header_len = 0;
		char *end = NULL;

		while (header_len < sizeof(headers) - 1) {
			if (!stream_current(generation)) {
				zsock_close(sock);
				return -ECANCELED;
			}
			ssize_t received = zsock_recv(sock, headers + header_len,
						      sizeof(headers) - 1 - header_len, 0);

			if (!stream_current(generation)) {
				zsock_close(sock);
				return -ECANCELED;
			}
			if (received < 0) {
				ret = -errno;
				LOG_ERR("Reading radio response failed: %d", errno);
				zsock_close(sock);
				return ret;
			}
			if (received == 0) {
				zsock_close(sock);
				return -ECONNRESET;
			}

			header_len += received;
			headers[header_len] = '\0';
			end = strstr(headers, "\r\n\r\n");
			if (end) {
				break;
			}
		}

		if (!end) {
			zsock_close(sock);
			return -EMSGSIZE;
		}

		int status = 0;

		if (sscanf(headers, "HTTP/%*s %d", &status) != 1 &&
		    sscanf(headers, "ICY %d", &status) != 1) {
			zsock_close(sock);
			return -EPROTO;
		}

		if (status >= 300 && status < 400) {
			char *location = find_header(headers, "Location");

			if (!location || redirect == MAX_REDIRECTS) {
				zsock_close(sock);
				return -ELOOP;
			}

			char *location_end = strstr(location, "\r\n");

			if (!location_end) {
				zsock_close(sock);
				return -EPROTO;
			}
			*location_end = '\0';
			ret = follow_redirect(location, host, sizeof(host), path, sizeof(path));
			zsock_close(sock);
			if (ret) {
				LOG_ERR("Unsupported NRK radio redirect: %d", ret);
				return ret;
			}
			continue;
		}

		if (status != 200) {
			LOG_ERR("NRK radio returned HTTP status %d", status);
			zsock_close(sock);
			return -EIO;
		}

		size_t body_offset = (size_t)(end + 4 - headers);

		*input_len = header_len - body_offset;
		if (*input_len > MP3_BUFFER_LEN) {
			zsock_close(sock);
			return -EMSGSIZE;
		}
		memcpy(input, headers + body_offset, *input_len);
		*sock_out = sock;
		LOG_INF("Connected to %s stream at %s", stations[station].name, host);
		return 0;
	}

	return -ELOOP;
}

static int decode_stream(size_t station, atomic_val_t generation, int64_t *last_progress)
{
	int sock = -1;
	mp3dec_t decoder;
	mp3dec_init(&decoder);
	uint8_t input[MP3_BUFFER_LEN];
	size_t input_len = 0;
	mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
	mp3dec_frame_info_t info = {0};
	int ret;

	ret = open_radio_stream(&sock, input, &input_len, station, generation);
	if (ret) {
		return ret;
	}

	int64_t last_decoded = k_uptime_get();

	while (stream_current(generation)) {
		int samples = 0;

		if (k_uptime_get() - last_decoded >= STREAM_STALL_MS) {
			LOG_WRN("No decoded radio audio for %d ms; reopening stream",
				STREAM_STALL_MS);
			ret = -ETIMEDOUT;
			break;
		}

		memset(&info, 0, sizeof(info));
		/* Short input can make minimp3 discard an incomplete frame and reset its reservoir. */
		if (input_len >= MP3_MIN_DECODE_BYTES) {
			samples = mp3dec_decode_frame(&decoder, input, input_len, pcm, &info);
		}

		if (info.frame_bytes > 0) {
			if ((size_t)info.frame_bytes > input_len) {
				ret = -EPROTO;
				break;
			}

			if (samples > 0) {
				if (info.layer != 3 || info.hz != CONFIG_NRF_AUDIO_SAMPLE_RATE_HZ ||
				    (info.channels != 1 && info.channels != 2) ||
				    samples > MINIMP3_MAX_SAMPLES_PER_FRAME / info.channels) {
					LOG_ERR("Unsupported NRK audio frame: layer %d, %d Hz, %d ch",
						info.layer, info.hz, info.channels);
					ret = -ENOTSUP;
					break;
				}

				ret = append_decoded_samples(pcm, samples, info.channels, generation);
				if (ret) {
					break;
				}
				last_decoded = k_uptime_get();
				*last_progress = last_decoded;
			}

			input_len -= info.frame_bytes;
			memmove(input, input + info.frame_bytes, input_len);
			continue;
		}

		if (input_len == sizeof(input)) {
			LOG_WRN("Discarding invalid MP3 stream data");
			memmove(input, input + 1, --input_len);
			continue;
		}

		ssize_t received = zsock_recv(sock, input + input_len,
					      sizeof(input) - input_len, 0);

		if (received < 0) {
			if (!stream_current(generation)) {
				ret = -ECANCELED;
				break;
			}
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
				continue;
			}
			LOG_ERR("NRK radio receive failed: %d", errno);
			ret = -errno;
			break;
		}
		if (received == 0) {
			ret = -ECONNRESET;
			break;
		}
		input_len += received;
	}

	zsock_close(sock);
	return stream_current(generation) ? ret : -ECANCELED;
}

static void recover_network(int64_t *last_progress)
{
	int64_t now = k_uptime_get();

	if (now - *last_progress < NETWORK_RECOVERY_MS) {
		return;
	}
	/* Rate-limit recovery attempts, including failed attempts. */
	*last_progress = now;

	struct net_if *iface = net_if_get_first_wifi();

	if (!iface) {
		LOG_ERR("Cannot recover radio network: no Wi-Fi interface");
		return;
	}
	LOG_WRN("No radio progress for %d ms; restarting Wi-Fi interface", NETWORK_RECOVERY_MS);
	int ret = net_if_down(iface);

	if (ret && ret != -EALREADY) {
		LOG_ERR("Cannot take radio Wi-Fi interface down: %d", ret);
		return;
	}
	ret = net_if_up(iface);
	if (ret && ret != -EALREADY) {
		LOG_ERR("Cannot bring radio Wi-Fi interface up: %d", ret);
	}
}

static void radio_stream_thread(void *arg1, void *arg2, void *arg3)
{
	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	while (true) {
		k_sem_take(&stream_start, K_FOREVER);
		int64_t last_progress = k_uptime_get();

		while (atomic_get(&radio_active)) {
			recover_network(&last_progress);
			k_mutex_lock(&audio_lock, K_FOREVER);
			size_t station = station_index;
			atomic_val_t generation = atomic_get(&stream_generation);

			k_mutex_unlock(&audio_lock);
			int ret = decode_stream(station, generation, &last_progress);

			if (stream_current(generation)) {
				LOG_WRN("NRK stream ended (%d); reconnecting", ret);
				k_mutex_lock(&audio_lock, K_FOREVER);
				reset_buffer();
				k_mutex_unlock(&audio_lock);
				k_sem_take(&stream_start, K_SECONDS(HTTP_RETRY_SECONDS));
			}
		}
	}
}

static void submit_frame(void)
{
	struct net_buf *frame = net_buf_alloc(&nrk_frame_pool, K_NO_WAIT);

	if (!frame) {
		LOG_WRN_RATELIMIT("NRK audio frame pool exhausted");
		return;
	}

	struct audio_metadata *meta = net_buf_user_data(frame);

	*meta = (struct audio_metadata){
		.data_coding = PCM,
		.data_len_us = 10000,
		.sample_rate_hz = CONFIG_NRF_AUDIO_SAMPLE_RATE_HZ,
		.bits_per_sample = 16,
		.carried_bits_per_sample = 16,
		.bytes_per_location = FRAME_SAMPLES * sizeof(int16_t),
		.interleaved = true,
		.locations = BT_AUDIO_LOCATION_FRONT_LEFT | BT_AUDIO_LOCATION_FRONT_RIGHT,
	};

	k_mutex_lock(&audio_lock, K_FOREVER);
	if (!atomic_get(&radio_active)) {
		k_mutex_unlock(&audio_lock);
		net_buf_unref(frame);
		return;
	}

	const size_t prompt = stations[station_index].prompt;

	if (prompt_frame < nrk_station_prompts[prompt].frames) {
		const uint8_t *encoded = station_prompt_data + nrk_station_prompts[prompt].offset +
					 prompt_frame * NRK_PROMPT_FRAME_BYTES;

		meta->data_coding = LC3;
		meta->bitrate_bps = NRK_PROMPT_BITRATE;
		meta->bytes_per_location = NRK_PROMPT_FRAME_BYTES;
		meta->interleaved = false;
		net_buf_add_mem(frame, encoded, NRK_PROMPT_FRAME_BYTES);
		net_buf_add_mem(frame, encoded, NRK_PROMPT_FRAME_BYTES);

		int ret = k_msgq_put(output_queue, &frame, K_NO_WAIT);

		if (!ret) {
			prompt_frame++;
		}
		k_mutex_unlock(&audio_lock);
		if (ret) {
			LOG_WRN_RATELIMIT("NRK announcement encoder queue full");
			net_buf_unref(frame);
		}
		return;
	}

	uint8_t *data = net_buf_add(frame, FRAME_SAMPLES * SAMPLE_BYTES);

	if (!primed && sample_count >= PREFILL_SAMPLES) {
		primed = true;
		LOG_INF("NRK radio playback started");
	}
	if (!primed || sample_count < FRAME_SAMPLES) {
		memset(data, 0, FRAME_SAMPLES * SAMPLE_BYTES);
		if (primed) {
			LOG_WRN_RATELIMIT("NRK radio buffer underrun; rebuffering");
			reset_buffer();
		}
	} else {
		for (size_t i = 0; i < FRAME_SAMPLES; i++) {
			size_t pos = (read_pos + i) % RING_SAMPLES;

			sys_put_le16((uint16_t)pcm_ring[pos][0], data + i * SAMPLE_BYTES);
			sys_put_le16((uint16_t)pcm_ring[pos][1],
				     data + i * SAMPLE_BYTES + sizeof(int16_t));
		}
		read_pos = (read_pos + FRAME_SAMPLES) % RING_SAMPLES;
		sample_count -= FRAME_SAMPLES;
	}

	int ret = k_msgq_put(output_queue, &frame, K_NO_WAIT);

	k_mutex_unlock(&audio_lock);
	if (ret) {
		LOG_WRN_RATELIMIT("NRK audio encoder queue full");
		net_buf_unref(frame);
	}
}

static void radio_playback_thread(void *arg1, void *arg2, void *arg3)
{
	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	while (true) {
		k_sem_take(&playback_start, K_FOREVER);
		int64_t next = k_uptime_get();

		while (atomic_get(&radio_active)) {
			submit_frame();
			next += 10;
			if (k_uptime_get() >= next) {
				LOG_WRN_RATELIMIT("NRK audio playback deadline missed");
				next = k_uptime_get() + 10;
			}
			k_sleep(K_TIMEOUT_ABS_MS(next));
		}
	}
}

/* Decoder state, scratch space and stream buffers need more than 36 KiB of stack. */
K_THREAD_DEFINE(nrk_stream_thread_id, 49152, radio_stream_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(8), 0, -1);
K_THREAD_DEFINE(nrk_playback_thread_id, 3072, radio_playback_thread, NULL, NULL, NULL,
		K_PRIO_PREEMPT(5), 0, -1);

int audio_nrk_radio_init(void)
{
	k_thread_start(nrk_stream_thread_id);
	k_thread_start(nrk_playback_thread_id);
	return 0;
}

int audio_nrk_radio_start(struct k_msgq *queue)
{
	if (!queue) {
		return -EINVAL;
	}

	k_mutex_lock(&audio_lock, K_FOREVER);
	output_queue = queue;
	discard_buffered_audio();
	prompt_frame = 0;
	atomic_inc(&stream_generation);
	atomic_set(&radio_active, 1);
	LOG_INF("Selected station: %s", stations[station_index].name);
	k_mutex_unlock(&audio_lock);

	k_sem_give(&stream_start);
	k_sem_give(&playback_start);
	return 0;
}

void audio_nrk_radio_stop(void)
{
	k_mutex_lock(&audio_lock, K_FOREVER);
	atomic_clear(&radio_active);
	atomic_inc(&stream_generation);
	discard_buffered_audio();
	k_mutex_unlock(&audio_lock);
	k_sem_give(&stream_start);
}

int audio_nrk_radio_station_step(int direction)
{
	if (direction != -1 && direction != 1) {
		LOG_ERR("Invalid NRK station direction: %d", direction);
		return -EINVAL;
	}

	k_mutex_lock(&audio_lock, K_FOREVER);
	if (direction > 0) {
		station_index = (station_index + 1) % ARRAY_SIZE(stations);
	} else {
		station_index = station_index == 0 ? ARRAY_SIZE(stations) - 1 : station_index - 1;
	}
	/* Invalidate in-flight audio even if rapid presses return to the same station. */
	atomic_inc(&stream_generation);
	discard_buffered_audio();
	prompt_frame = 0;
	LOG_INF("Selected station: %s", stations[station_index].name);
	k_mutex_unlock(&audio_lock);
	k_sem_give(&stream_start);
	return 0;
}
