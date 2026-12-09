#include "../code/qcommon/chat_channel.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_CLIENTS 100
#define TEST_RED_END 40
#define TEST_BLUE_END 80

static chat_channel_router_t *MakeRouter(int queue_capacity, int rate_limit) {
	chat_channel_config_t config;

	config.max_clients = TEST_CLIENTS;
	config.queue_capacity = queue_capacity;
	config.rate_limit = rate_limit;
	config.rate_window_ms = 1000;
	return ChatChannel_Create(&config);
}

static void JoinPlayers(chat_channel_router_t *router) {
	int i;

	for (i = 0; i < TEST_RED_END; i++) {
		assert(ChatChannel_Join(router, i, 0, 0) == CHAT_CHANNEL_OK);
	}
	for (; i < TEST_BLUE_END; i++) {
		assert(ChatChannel_Join(router, i, 1, 0) == CHAT_CHANNEL_OK);
	}
	for (; i < TEST_CLIENTS; i++) {
		assert(ChatChannel_Join(router, i, -1, 1) == CHAT_CHANNEL_OK);
	}
}

static int HasRecipient(const chat_channel_message_t *message, int client) {
	return (message->recipients[client >> 6] & (UINT64_C(1) << (client & 63))) != 0;
}

static void AssertRange(const chat_channel_message_t *message, int first, int last,
	int expected) {
	int i;

	for (i = first; i < last; i++) {
		assert(HasRecipient(message, i) == expected);
	}
}

static chat_channel_message_t DrainOne(chat_channel_router_t *router) {
	chat_channel_message_t message;
	int count;

	count = ChatChannel_Drain(router, &message, 1);
	assert(count == 1);
	return message;
}

static void TestChannelIsolation(void) {
	chat_channel_router_t *router = MakeRouter(64, 0);
	chat_channel_message_t message;
	char text[CHAT_CHANNEL_MAX_MESSAGE + 2];

	assert(router != NULL);
	JoinPlayers(router);

	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PUBLIC, 0,
		"public", 0) == CHAT_CHANNEL_OK);
	message = DrainOne(router);
	assert(message.channel == CHAT_CHANNEL_PUBLIC);
	AssertRange(&message, 0, TEST_CLIENTS, 1);
	assert(message.sender == 0);
	assert(!strcmp(message.text, "public"));

	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_TEAM, 0,
		"red", 0) == CHAT_CHANNEL_OK);
	message = DrainOne(router);
	assert(message.channel == CHAT_CHANNEL_TEAM);
	AssertRange(&message, 0, TEST_RED_END, 1);
	AssertRange(&message, TEST_RED_END, TEST_CLIENTS, 0);

	assert(ChatChannel_SendOnChannel(router, 50, CHAT_CHANNEL_TEAM, 0,
		"blue", 0) == CHAT_CHANNEL_OK);
	message = DrainOne(router);
	AssertRange(&message, TEST_RED_END, TEST_BLUE_END, 1);
	AssertRange(&message, 0, TEST_RED_END, 0);
	AssertRange(&message, TEST_BLUE_END, TEST_CLIENTS, 0);

	assert(ChatChannel_SendOnChannel(router, 90, CHAT_CHANNEL_SPECTATOR, 0,
		"spec", 0) == CHAT_CHANNEL_OK);
	message = DrainOne(router);
	assert(message.channel == CHAT_CHANNEL_SPECTATOR);
	AssertRange(&message, TEST_BLUE_END, TEST_CLIENTS, 1);
	AssertRange(&message, 0, TEST_BLUE_END, 0);

	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 55,
		"secret", 0) == CHAT_CHANNEL_OK);
	message = DrainOne(router);
	assert(message.channel == CHAT_CHANNEL_PRIVATE);
	assert(message.target == 55);
	AssertRange(&message, 55, 56, 1);
	AssertRange(&message, 0, 55, 0);
	AssertRange(&message, 56, TEST_CLIENTS, 0);

	assert(ChatChannel_SetChannel(router, 0, CHAT_CHANNEL_TEAM) == CHAT_CHANNEL_OK);
	assert(ChatChannel_Send(router, 0, 0, "switched", 0) == CHAT_CHANNEL_OK);
	message = DrainOne(router);
	assert(message.channel == CHAT_CHANNEL_TEAM);
	AssertRange(&message, 0, TEST_RED_END, 1);
	AssertRange(&message, TEST_RED_END, TEST_CLIENTS, 0);

	assert(ChatChannel_SendOnChannel(router, 0, (chat_channel_t)999, 0,
		"forged", 0) == CHAT_CHANNEL_ERROR_INVALID_CHANNEL);
	assert(ChatChannel_SendNamed(router, 0, "red", 0,
		"forged", 0) == CHAT_CHANNEL_ERROR_INVALID_CHANNEL);
	assert(ChatChannel_SendNamed(router, 0, "team;public", 0,
		"forged", 0) == CHAT_CHANNEL_ERROR_INVALID_CHANNEL);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PUBLIC, 0,
		"", 0) == CHAT_CHANNEL_ERROR_EMPTY_MESSAGE);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PUBLIC, 0,
		NULL, 0) == CHAT_CHANNEL_ERROR_INVALID_ARGUMENT);
	memset(text, 'x', sizeof(text) - 1);
	text[sizeof(text) - 1] = '\0';
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PUBLIC, 0,
		text, 0) == CHAT_CHANNEL_ERROR_MESSAGE_TOO_LONG);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1000,
		"bad target", 0) == CHAT_CHANNEL_ERROR_INVALID_TARGET);
	assert(ChatChannel_SendOnChannel(router, 1000, CHAT_CHANNEL_PUBLIC, 0,
		"bad sender", 0) == CHAT_CHANNEL_ERROR_UNKNOWN_CLIENT);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_SPECTATOR, 0,
		"not a spectator", 0) == CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED);
	assert(ChatChannel_SendOnChannel(router, 90, CHAT_CHANNEL_TEAM, 0,
		"spectator team", 0) == CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED);

	assert(ChatChannel_Pending(router) == 0);
	ChatChannel_Destroy(router);
}

static void TestQueueAndRateLimits(void) {
	chat_channel_router_t *router = MakeRouter(4, 0);
	chat_channel_stats_t stats;
	int i;

	assert(router != NULL);
	JoinPlayers(router);
	for (i = 0; i < 4; i++) {
		assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1,
			"queued", 0) == CHAT_CHANNEL_OK);
	}
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1,
		"overflow", 0) == CHAT_CHANNEL_ERROR_QUEUE_FULL);
	assert(ChatChannel_Pending(router) == 4);
	ChatChannel_GetStats(router, &stats);
	assert(stats.accepted == 4);
	assert(stats.rejected == 1);
	assert(stats.rejected_reasons[CHAT_CHANNEL_ERROR_QUEUE_FULL] == 1);
	assert(stats.queued == 4);
	assert(stats.queue_high_watermark == 4);
	ChatChannel_Destroy(router);

	router = MakeRouter(CHAT_CHANNEL_MAX_QUEUE, 2);
	assert(router != NULL);
	JoinPlayers(router);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1,
		"one", 0) == CHAT_CHANNEL_OK);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1,
		"two", 0) == CHAT_CHANNEL_OK);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1,
		"three", 0) == CHAT_CHANNEL_ERROR_RATE_LIMITED);
	assert(ChatChannel_SendOnChannel(router, 0, CHAT_CHANNEL_PRIVATE, 1,
		"next window", 1000) == CHAT_CHANNEL_OK);
	ChatChannel_GetStats(router, &stats);
	assert(stats.rejected_reasons[CHAT_CHANNEL_ERROR_RATE_LIMITED] == 1);
	ChatChannel_Destroy(router);
}

typedef struct {
	chat_channel_router_t *router;
	int client;
	const char *text;
	atomic_int *failures;
} sender_arg_t;

typedef struct {
	chat_channel_router_t *router;
	atomic_int *stop;
	atomic_int *failures;
	atomic_uint *checked;
} receiver_arg_t;

static void *SenderThread(void *opaque) {
	sender_arg_t *arg = (sender_arg_t *)opaque;
	chat_channel_t channel;
	int error;
	int i;

	for (i = 0; i < 50; i++) {
		if (arg->client < TEST_BLUE_END) {
			channel = (arg->client + i) % 3 == 0 ?
				CHAT_CHANNEL_PRIVATE : CHAT_CHANNEL_PUBLIC;
			if ((arg->client + i) % 2) {
				channel = CHAT_CHANNEL_TEAM;
			}
		} else {
			channel = (arg->client + i) % 2 ?
				CHAT_CHANNEL_SPECTATOR : CHAT_CHANNEL_PUBLIC;
		}
		error = ChatChannel_SetChannel(arg->router, arg->client, channel);
		if (error != CHAT_CHANNEL_OK) {
			atomic_fetch_add(arg->failures, 1);
			continue;
		}
		error = ChatChannel_Send(arg->router, arg->client, 1, arg->text, 0);
		if (error != CHAT_CHANNEL_OK && error != CHAT_CHANNEL_ERROR_QUEUE_FULL &&
			error != CHAT_CHANNEL_ERROR_RATE_LIMITED) {
			atomic_fetch_add(arg->failures, 1);
		}
	}
	return NULL;
}

static void *ReceiverThread(void *opaque) {
	receiver_arg_t *arg = (receiver_arg_t *)opaque;
	chat_channel_message_t message;
	int count;
	int i;

	while (!atomic_load(arg->stop)) {
		count = ChatChannel_Drain(arg->router, &message, 1);
		if (count < 0) {
			atomic_fetch_add(arg->failures, 1);
			break;
		}
		if (!count) {
			continue;
		}
		switch (message.channel) {
		case CHAT_CHANNEL_PUBLIC:
			for (i = 0; i < TEST_CLIENTS; i++) {
				if (!HasRecipient(&message, i)) {
					atomic_fetch_add(arg->failures, 1);
				}
			}
			break;
		case CHAT_CHANNEL_TEAM:
			if (message.sender >= TEST_BLUE_END) {
				atomic_fetch_add(arg->failures, 1);
				break;
			}
			for (i = 0; i < TEST_CLIENTS; i++) {
				int expected = message.sender < TEST_RED_END ?
					i < TEST_RED_END : (i >= TEST_RED_END && i < TEST_BLUE_END);

				if (HasRecipient(&message, i) != expected) {
					atomic_fetch_add(arg->failures, 1);
				}
			}
			break;
		case CHAT_CHANNEL_SPECTATOR:
			if (message.sender < TEST_BLUE_END) {
				atomic_fetch_add(arg->failures, 1);
				break;
			}
			for (i = 0; i < TEST_CLIENTS; i++) {
				int expected = i >= TEST_BLUE_END;

				if (HasRecipient(&message, i) != expected) {
					atomic_fetch_add(arg->failures, 1);
				}
			}
			break;
		case CHAT_CHANNEL_PRIVATE:
			if (message.target != 1) {
				atomic_fetch_add(arg->failures, 1);
			}
			for (i = 0; i < TEST_CLIENTS; i++) {
				int expected = i == 1;

				if (HasRecipient(&message, i) != expected) {
					atomic_fetch_add(arg->failures, 1);
				}
			}
			break;
		default:
			atomic_fetch_add(arg->failures, 1);
			break;
		}
		atomic_fetch_add(arg->checked, 1);
	}
	return NULL;
}

static void TestConcurrentSenders(void) {
	chat_channel_router_t *router = MakeRouter(CHAT_CHANNEL_MAX_QUEUE, 0);
	pthread_t senders[TEST_CLIENTS];
	pthread_t receiver;
	sender_arg_t send_args[TEST_CLIENTS];
	receiver_arg_t receiver_arg;
	atomic_int stop = 0;
	atomic_int failures = 0;
	atomic_uint checked = 0;
	chat_channel_stats_t stats;
	int i;

	assert(router != NULL);
	JoinPlayers(router);
	receiver_arg.router = router;
	receiver_arg.stop = &stop;
	receiver_arg.failures = &failures;
	receiver_arg.checked = &checked;
	assert(pthread_create(&receiver, NULL, ReceiverThread, &receiver_arg) == 0);

	for (i = 0; i < TEST_CLIENTS; i++) {
		send_args[i].router = router;
		send_args[i].client = i;
		send_args[i].text = "concurrent";
		send_args[i].failures = &failures;
		assert(pthread_create(&senders[i], NULL, SenderThread, &send_args[i]) == 0);
	}
	for (i = 0; i < TEST_CLIENTS; i++) {
		assert(pthread_join(senders[i], NULL) == 0);
	}

	while (ChatChannel_Pending(router) > 0) {
		sched_yield();
	}
	atomic_store(&stop, 1);
	assert(pthread_join(receiver, NULL) == 0);
	ChatChannel_GetStats(router, &stats);
	assert(atomic_load(&failures) == 0);
	assert(atomic_load(&checked) > 0);
	assert(stats.queued == 0);
	assert(stats.queue_high_watermark <= CHAT_CHANNEL_MAX_QUEUE);
	ChatChannel_Destroy(router);
}

int main(void) {
	TestChannelIsolation();
	TestQueueAndRateLimits();
	TestConcurrentSenders();
	puts("chat_channel_test: PASS");
	return 0;
}
