#define _POSIX_C_SOURCE 200809L

#include "../code/qcommon/chat_channel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BENCH_CLIENTS 100
#define BENCH_ITERATIONS 100000

typedef struct {
	int inuse;
	int connected;
	int team;
	int spectator;
} bench_client_t;

static uint64_t NowNs(void) {
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static uint64_t BaselineDispatch(bench_client_t *clients, int channel, const char *text) {
	char name[64];
	char message[CHAT_CHANNEL_MAX_MESSAGE + 96];
	char copied[CHAT_CHANNEL_MAX_MESSAGE + 1];
	uint64_t checksum = 0;
	int i;

	snprintf(name, sizeof(name), "[player%02d]: ", 0);
	strncpy(copied, text, sizeof(copied) - 1);
	copied[sizeof(copied) - 1] = '\0';

	for (i = 0; i < BENCH_CLIENTS; i++) {
		if (!clients[i].inuse || !clients[i].connected) {
			continue;
		}
		if (channel == CHAT_CHANNEL_TEAM &&
			(clients[i].spectator || clients[i].team != clients[0].team)) {
			continue;
		}
		if (channel == CHAT_CHANNEL_SPECTATOR && !clients[i].spectator) {
			continue;
		}
		snprintf(message, sizeof(message), "%s\"%s%s\"", channel == CHAT_CHANNEL_TEAM ?
			"tchat " : channel == CHAT_CHANNEL_SPECTATOR ? "schat " : "chat ",
			name, copied);
		checksum += strlen(message);
	}
	return checksum;
}

static uint64_t RouterDispatch(chat_channel_router_t *router, int channel,
	const char *text, chat_channel_message_t *messages, int *ok) {
	uint64_t checksum = 0;
	int count;
	int i;

	if (ChatChannel_SendOnChannel(router, 0, (chat_channel_t)channel, 1,
		text, 0) != CHAT_CHANNEL_OK) {
		*ok = 0;
		return 0;
	}
	count = ChatChannel_Drain(router, messages, CHAT_CHANNEL_MAX_QUEUE);
	if (count != 1) {
		*ok = 0;
		return 0;
	}
	for (i = 0; i < count; i++) {
		checksum += messages[i].text_length;
	}
	return checksum;
}

static uint64_t RunBaseline(bench_client_t *clients) {
	uint64_t start = NowNs();
	uint64_t checksum = 0;
	int i;

	for (i = 0; i < BENCH_ITERATIONS; i++) {
		checksum += BaselineDispatch(clients, CHAT_CHANNEL_PUBLIC, "benchmark message");
	}
	if (checksum == 0) {
		abort();
	}
	return NowNs() - start;
}

static uint64_t RunRouter(chat_channel_router_t *router,
	chat_channel_message_t *messages) {
	uint64_t start = NowNs();
	uint64_t checksum = 0;
	int ok = 1;
	int i;

	for (i = 0; i < BENCH_ITERATIONS; i++) {
		checksum += RouterDispatch(router, CHAT_CHANNEL_PUBLIC,
			"benchmark message", messages, &ok);
	}
	if (!ok || checksum == 0) {
		abort();
	}
	return NowNs() - start;
}

int main(void) {
	chat_channel_config_t config = {
		BENCH_CLIENTS,
		CHAT_CHANNEL_MAX_QUEUE,
		0,
		1000
	};
	chat_channel_router_t *router = ChatChannel_Create(&config);
	bench_client_t clients[BENCH_CLIENTS];
	chat_channel_message_t *messages;
	uint64_t baseline_ns;
	uint64_t router_ns;
	double ratio;
	int i;

	if (!router) {
		fputs("failed to create router\n", stderr);
		return 1;
	}
	messages = (chat_channel_message_t *)calloc(CHAT_CHANNEL_MAX_QUEUE, sizeof(*messages));
	if (!messages) {
		ChatChannel_Destroy(router);
		return 1;
	}

	for (i = 0; i < BENCH_CLIENTS; i++) {
		clients[i].inuse = 1;
		clients[i].connected = 1;
		clients[i].team = i < BENCH_CLIENTS / 2 ? 0 : 1;
		clients[i].spectator = 0;
		if (ChatChannel_Join(router, i, clients[i].team, 0) != CHAT_CHANNEL_OK) {
			return 1;
		}
	}

	baseline_ns = RunBaseline(clients);
	router_ns = RunRouter(router, messages);
	ratio = (double)router_ns / (double)baseline_ns;

	printf("baseline: %llu ns\n", (unsigned long long)baseline_ns);
	printf("router:   %llu ns\n", (unsigned long long)router_ns);
	printf("ratio:    %.4fx (limit 1.05x)\n", ratio);

	free(messages);
	ChatChannel_Destroy(router);
	return ratio <= 1.05 ? 0 : 1;
}
