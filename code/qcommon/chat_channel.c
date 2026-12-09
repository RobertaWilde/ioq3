#include "chat_channel.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
typedef CRITICAL_SECTION chat_channel_lock_t;
#else
#include <pthread.h>
typedef pthread_mutex_t chat_channel_lock_t;
#endif

typedef struct {
	int joined;
	int spectator;
	int team;
	chat_channel_t channel;
	uint64_t rate_window_start;
	int rate_count;
} chat_channel_client_t;

struct chat_channel_router_s {
	chat_channel_lock_t lock;
	int max_clients;
	int queue_capacity;
	int rate_limit;
	int rate_window_ms;
	chat_channel_client_t clients[CHAT_CHANNEL_MAX_CLIENTS];
	uint64_t public_mask[CHAT_CHANNEL_RECIPIENT_WORDS];
	uint64_t spectator_mask[CHAT_CHANNEL_RECIPIENT_WORDS];
	uint64_t team_masks[CHAT_CHANNEL_MAX_TEAMS][CHAT_CHANNEL_RECIPIENT_WORDS];
	chat_channel_message_t queue[CHAT_CHANNEL_MAX_QUEUE];
	int queue_head;
	int queue_tail;
	int queue_count;
	uint64_t sequence;
	chat_channel_stats_t stats;
};

static void ChatChannel_Lock(chat_channel_router_t *router) {
#if defined(_WIN32)
	EnterCriticalSection(&router->lock);
#else
	pthread_mutex_lock(&router->lock);
#endif
}

static void ChatChannel_Unlock(chat_channel_router_t *router) {
#if defined(_WIN32)
	LeaveCriticalSection(&router->lock);
#else
	pthread_mutex_unlock(&router->lock);
#endif
}

static void ChatChannel_RecordRejection(chat_channel_router_t *router,
	chat_channel_error_t error) {
	if (error <= CHAT_CHANNEL_OK || error >= CHAT_CHANNEL_ERROR_COUNT) {
		return;
	}
	router->stats.rejected++;
	router->stats.rejected_reasons[error]++;
}

static void ChatChannel_SetBit(uint64_t *mask, uint32_t client) {
	mask[client >> 6] |= UINT64_C(1) << (client & 63);
}

static void ChatChannel_RebuildMasks(chat_channel_router_t *router) {
	int i;

	memset(router->public_mask, 0, sizeof(router->public_mask));
	memset(router->spectator_mask, 0, sizeof(router->spectator_mask));
	memset(router->team_masks, 0, sizeof(router->team_masks));

	for (i = 0; i < router->max_clients; i++) {
		const chat_channel_client_t *client = &router->clients[i];

		if (!client->joined) {
			continue;
		}
		ChatChannel_SetBit(router->public_mask, (uint32_t)i);
		if (client->spectator) {
			ChatChannel_SetBit(router->spectator_mask, (uint32_t)i);
		} else if (client->team >= 0 && client->team < CHAT_CHANNEL_MAX_TEAMS) {
			ChatChannel_SetBit(router->team_masks[client->team], (uint32_t)i);
		}
	}
}

static chat_channel_error_t ChatChannel_GetClient(chat_channel_router_t *router,
	uint32_t client_num, chat_channel_client_t **client) {
	if (client_num >= (uint32_t)router->max_clients) {
		return CHAT_CHANNEL_ERROR_UNKNOWN_CLIENT;
	}
	*client = &router->clients[client_num];
	if (!(*client)->joined) {
		return CHAT_CHANNEL_ERROR_NOT_JOINED;
	}
	return CHAT_CHANNEL_OK;
}

static chat_channel_error_t ChatChannel_CheckText(const char *text, uint32_t *length) {
	uint32_t i;

	if (!text) {
		return CHAT_CHANNEL_ERROR_INVALID_ARGUMENT;
	}
	if (!text[0]) {
		return CHAT_CHANNEL_ERROR_EMPTY_MESSAGE;
	}
	for (i = 0; i < CHAT_CHANNEL_MAX_MESSAGE; i++) {
		if (!text[i]) {
			*length = i;
			return CHAT_CHANNEL_OK;
		}
	}
	return CHAT_CHANNEL_ERROR_MESSAGE_TOO_LONG;
}

static chat_channel_error_t ChatChannel_QueueLocked(chat_channel_router_t *router,
	uint32_t sender, uint32_t target, chat_channel_t channel,
	const uint64_t *recipients, const char *text, uint32_t text_length) {
	chat_channel_message_t *message;

	message = &router->queue[router->queue_tail];
	memset(message, 0, sizeof(*message));
	message->sequence = ++router->sequence;
	message->sender = sender;
	message->target = target;
	message->channel = channel;
	message->text_length = text_length;
	memcpy(message->recipients, recipients, sizeof(message->recipients));
	memcpy(message->text, text, text_length);
	message->text[text_length] = '\0';

	router->queue_tail = (router->queue_tail + 1) % router->queue_capacity;
	router->queue_count++;
	if ((uint32_t)router->queue_count > router->stats.queue_high_watermark) {
		router->stats.queue_high_watermark = (uint32_t)router->queue_count;
	}
	router->stats.accepted++;
	return CHAT_CHANNEL_OK;
}

static chat_channel_error_t ChatChannel_SendLocked(chat_channel_router_t *router,
	uint32_t sender_num, chat_channel_t channel, uint32_t target_num,
	const char *text, uint64_t now_ms) {
	chat_channel_client_t *sender;
	uint64_t recipients[CHAT_CHANNEL_RECIPIENT_WORDS] = { 0 };
	uint32_t routing_target = UINT32_MAX;
	uint32_t text_length;
	chat_channel_error_t error;

	error = ChatChannel_GetClient(router, sender_num, &sender);
	if (error != CHAT_CHANNEL_OK) {
		return error;
	}
	if ((int)channel < (int)CHAT_CHANNEL_PUBLIC ||
		channel >= CHAT_CHANNEL_INVALID) {
		return CHAT_CHANNEL_ERROR_INVALID_CHANNEL;
	}
	error = ChatChannel_CheckText(text, &text_length);
	if (error != CHAT_CHANNEL_OK) {
		return error;
	}

	switch (channel) {
	case CHAT_CHANNEL_PUBLIC:
		memcpy(recipients, router->public_mask, sizeof(recipients));
		break;
	case CHAT_CHANNEL_TEAM:
		if (sender->spectator || sender->team < 0 ||
			sender->team >= CHAT_CHANNEL_MAX_TEAMS) {
			return CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED;
		}
		memcpy(recipients, router->team_masks[sender->team], sizeof(recipients));
		break;
	case CHAT_CHANNEL_PRIVATE:
		if (target_num >= (uint32_t)router->max_clients ||
			!router->clients[target_num].joined) {
			return CHAT_CHANNEL_ERROR_INVALID_TARGET;
		}
		ChatChannel_SetBit(recipients, target_num);
		routing_target = target_num;
		break;
	case CHAT_CHANNEL_SPECTATOR:
		if (!sender->spectator) {
			return CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED;
		}
		memcpy(recipients, router->spectator_mask, sizeof(recipients));
		break;
	default:
		return CHAT_CHANNEL_ERROR_INVALID_CHANNEL;
	}

	if (router->queue_count >= router->queue_capacity) {
		return CHAT_CHANNEL_ERROR_QUEUE_FULL;
	}
	if (router->rate_limit > 0) {
		if (now_ms < sender->rate_window_start ||
			now_ms - sender->rate_window_start >= (uint64_t)router->rate_window_ms) {
			sender->rate_window_start = now_ms;
			sender->rate_count = 0;
		}
		if (sender->rate_count >= router->rate_limit) {
			return CHAT_CHANNEL_ERROR_RATE_LIMITED;
		}
	}

	error = ChatChannel_QueueLocked(router, sender_num, routing_target, channel,
		recipients, text, text_length);
	if (error == CHAT_CHANNEL_OK && router->rate_limit > 0) {
		sender->rate_count++;
	}
	return error;
}

chat_channel_router_t *ChatChannel_Create(const chat_channel_config_t *config) {
	chat_channel_config_t defaults;
	chat_channel_router_t *router;

	if (!config) {
		defaults.max_clients = CHAT_CHANNEL_MAX_CLIENTS;
		defaults.queue_capacity = CHAT_CHANNEL_DEFAULT_QUEUE_CAPACITY;
		defaults.rate_limit = CHAT_CHANNEL_DEFAULT_RATE_LIMIT;
		defaults.rate_window_ms = CHAT_CHANNEL_DEFAULT_RATE_WINDOW_MS;
		config = &defaults;
	}
	if (config->max_clients <= 0 || config->max_clients > CHAT_CHANNEL_MAX_CLIENTS ||
		config->queue_capacity <= 0 || config->queue_capacity > CHAT_CHANNEL_MAX_QUEUE ||
		config->rate_limit < 0 || config->rate_window_ms <= 0) {
		return NULL;
	}

	router = (chat_channel_router_t *)calloc(1, sizeof(*router));
	if (!router) {
		return NULL;
	}
	router->max_clients = config->max_clients;
	router->queue_capacity = config->queue_capacity;
	router->rate_limit = config->rate_limit;
	router->rate_window_ms = config->rate_window_ms;

#if defined(_WIN32)
	InitializeCriticalSection(&router->lock);
#else
	if (pthread_mutex_init(&router->lock, NULL) != 0) {
		free(router);
		return NULL;
	}
#endif
	return router;
}

void ChatChannel_Destroy(chat_channel_router_t *router) {
	if (!router) {
		return;
	}
#if defined(_WIN32)
	DeleteCriticalSection(&router->lock);
#else
	pthread_mutex_destroy(&router->lock);
#endif
	free(router);
}

chat_channel_error_t ChatChannel_Join(chat_channel_router_t *router, uint32_t client_num,
	int team, int spectator) {
	chat_channel_client_t *client;

	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	if (client_num >= (uint32_t)router->max_clients ||
		team < -1 || team >= CHAT_CHANNEL_MAX_TEAMS) {
		return CHAT_CHANNEL_ERROR_INVALID_ARGUMENT;
	}

	ChatChannel_Lock(router);
	client = &router->clients[client_num];
	if (!client->joined) {
		memset(client, 0, sizeof(*client));
		client->channel = CHAT_CHANNEL_PUBLIC;
	}
	client->joined = 1;
	client->spectator = spectator ? 1 : 0;
	client->team = client->spectator ? -1 : team;
	ChatChannel_RebuildMasks(router);
	ChatChannel_Unlock(router);
	return CHAT_CHANNEL_OK;
}

chat_channel_error_t ChatChannel_Leave(chat_channel_router_t *router, uint32_t client_num) {
	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	if (client_num >= (uint32_t)router->max_clients) {
		return CHAT_CHANNEL_ERROR_UNKNOWN_CLIENT;
	}

	ChatChannel_Lock(router);
	memset(&router->clients[client_num], 0, sizeof(router->clients[client_num]));
	ChatChannel_RebuildMasks(router);
	ChatChannel_Unlock(router);
	return CHAT_CHANNEL_OK;
}

chat_channel_error_t ChatChannel_SetChannel(chat_channel_router_t *router, uint32_t client_num,
	chat_channel_t channel) {
	chat_channel_client_t *client;
	chat_channel_error_t error;

	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	if ((int)channel < (int)CHAT_CHANNEL_PUBLIC || channel >= CHAT_CHANNEL_INVALID) {
		return CHAT_CHANNEL_ERROR_INVALID_CHANNEL;
	}

	ChatChannel_Lock(router);
	error = ChatChannel_GetClient(router, client_num, &client);
	if (error == CHAT_CHANNEL_OK) {
		if (channel == CHAT_CHANNEL_TEAM &&
			(client->spectator || client->team < 0 ||
			client->team >= CHAT_CHANNEL_MAX_TEAMS)) {
			error = CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED;
		} else if (channel == CHAT_CHANNEL_SPECTATOR && !client->spectator) {
			error = CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED;
		}
		if (error == CHAT_CHANNEL_OK) {
			client->channel = channel;
		}
	}
	ChatChannel_Unlock(router);
	return error;
}

chat_channel_error_t ChatChannel_GetChannel(chat_channel_router_t *router, uint32_t client_num,
	chat_channel_t *channel) {
	chat_channel_client_t *client;
	chat_channel_error_t error;

	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	if (!channel) {
		return CHAT_CHANNEL_ERROR_INVALID_ARGUMENT;
	}

	ChatChannel_Lock(router);
	error = ChatChannel_GetClient(router, client_num, &client);
	if (error == CHAT_CHANNEL_OK) {
		*channel = client->channel;
	}
	ChatChannel_Unlock(router);
	return error;
}

chat_channel_error_t ChatChannel_Send(chat_channel_router_t *router, uint32_t client_num,
	uint32_t target, const char *text, uint64_t now_ms) {
	chat_channel_client_t *client;
	chat_channel_t channel;
	chat_channel_error_t error;

	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}

	ChatChannel_Lock(router);
	error = ChatChannel_GetClient(router, client_num, &client);
	if (error != CHAT_CHANNEL_OK) {
		ChatChannel_RecordRejection(router, error);
		ChatChannel_Unlock(router);
		return error;
	}
	channel = client->channel;
	error = ChatChannel_SendLocked(router, client_num, channel, target, text, now_ms);
	if (error != CHAT_CHANNEL_OK) {
		ChatChannel_RecordRejection(router, error);
	}
	ChatChannel_Unlock(router);
	return error;
}

chat_channel_error_t ChatChannel_SendOnChannel(chat_channel_router_t *router,
	uint32_t client_num, chat_channel_t channel, uint32_t target,
	const char *text, uint64_t now_ms) {
	chat_channel_error_t error;

	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}

	ChatChannel_Lock(router);
	error = ChatChannel_SendLocked(router, client_num, channel, target, text, now_ms);
	if (error != CHAT_CHANNEL_OK) {
		ChatChannel_RecordRejection(router, error);
	}
	ChatChannel_Unlock(router);
	return error;
}

chat_channel_error_t ChatChannel_SendNamed(chat_channel_router_t *router, uint32_t client_num,
	const char *channel_name, uint32_t target, const char *text, uint64_t now_ms) {
	chat_channel_t channel;

	if (!router) {
		return CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	channel = ChatChannel_FromName(channel_name);
	if (channel == CHAT_CHANNEL_INVALID) {
		ChatChannel_Lock(router);
		ChatChannel_RecordRejection(router, CHAT_CHANNEL_ERROR_INVALID_CHANNEL);
		ChatChannel_Unlock(router);
		return CHAT_CHANNEL_ERROR_INVALID_CHANNEL;
	}
	return ChatChannel_SendOnChannel(router, client_num, channel, target, text, now_ms);
}

int ChatChannel_Drain(chat_channel_router_t *router, chat_channel_message_t *messages,
	int max_messages) {
	int count;
	int i;

	if (!router) {
		return -(int)CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	if (!messages || max_messages <= 0) {
		return -(int)CHAT_CHANNEL_ERROR_INVALID_ARGUMENT;
	}

	ChatChannel_Lock(router);
	count = router->queue_count < max_messages ? router->queue_count : max_messages;
	for (i = 0; i < count; i++) {
		chat_channel_message_t *message = &router->queue[router->queue_head];

		messages[i] = *message;
		memset(message, 0, sizeof(*message));
		router->queue_head = (router->queue_head + 1) % router->queue_capacity;
	}
	router->queue_count -= count;
	ChatChannel_Unlock(router);
	return count;
}

int ChatChannel_Pending(chat_channel_router_t *router) {
	int count;

	if (!router) {
		return -(int)CHAT_CHANNEL_ERROR_NOT_INITIALIZED;
	}
	ChatChannel_Lock(router);
	count = router->queue_count;
	ChatChannel_Unlock(router);
	return count;
}

void ChatChannel_GetStats(chat_channel_router_t *router, chat_channel_stats_t *stats) {
	if (!router || !stats) {
		return;
	}
	ChatChannel_Lock(router);
	*stats = router->stats;
	stats->queued = (uint32_t)router->queue_count;
	ChatChannel_Unlock(router);
}

chat_channel_t ChatChannel_FromName(const char *name) {
	if (!name) {
		return CHAT_CHANNEL_INVALID;
	}
	if (!strcmp(name, "public") || !strcmp(name, "say")) {
		return CHAT_CHANNEL_PUBLIC;
	}
	if (!strcmp(name, "team") || !strcmp(name, "say_team")) {
		return CHAT_CHANNEL_TEAM;
	}
	if (!strcmp(name, "private") || !strcmp(name, "tell")) {
		return CHAT_CHANNEL_PRIVATE;
	}
	if (!strcmp(name, "spectator") || !strcmp(name, "spectate") ||
		!strcmp(name, "say_spec") || !strcmp(name, "say_spectator")) {
		return CHAT_CHANNEL_SPECTATOR;
	}
	return CHAT_CHANNEL_INVALID;
}

const char *ChatChannel_Name(chat_channel_t channel) {
	switch (channel) {
	case CHAT_CHANNEL_PUBLIC:
		return "public";
	case CHAT_CHANNEL_TEAM:
		return "team";
	case CHAT_CHANNEL_PRIVATE:
		return "private";
	case CHAT_CHANNEL_SPECTATOR:
		return "spectator";
	default:
		return NULL;
	}
}
