#ifndef CHAT_CHANNEL_H
#define CHAT_CHANNEL_H

#include <stddef.h>
#include <stdint.h>

#define CHAT_CHANNEL_MAX_CLIENTS 128
#define CHAT_CHANNEL_MAX_MESSAGE 150
#define CHAT_CHANNEL_MAX_QUEUE 256
#define CHAT_CHANNEL_MAX_TEAMS 16

#define CHAT_CHANNEL_DEFAULT_QUEUE_CAPACITY 64
#define CHAT_CHANNEL_DEFAULT_RATE_LIMIT 20
#define CHAT_CHANNEL_DEFAULT_RATE_WINDOW_MS 1000

#define CHAT_CHANNEL_RECIPIENT_WORDS ((CHAT_CHANNEL_MAX_CLIENTS + 63) / 64)

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
	CHAT_CHANNEL_PUBLIC = 0,
	CHAT_CHANNEL_TEAM,
	CHAT_CHANNEL_PRIVATE,
	CHAT_CHANNEL_SPECTATOR,
	CHAT_CHANNEL_INVALID
} chat_channel_t;

typedef enum {
	CHAT_CHANNEL_OK = 0,
	CHAT_CHANNEL_ERROR_INVALID_ARGUMENT,
	CHAT_CHANNEL_ERROR_NOT_INITIALIZED,
	CHAT_CHANNEL_ERROR_UNKNOWN_CLIENT,
	CHAT_CHANNEL_ERROR_NOT_JOINED,
	CHAT_CHANNEL_ERROR_INVALID_CHANNEL,
	CHAT_CHANNEL_ERROR_CHANNEL_NOT_ALLOWED,
	CHAT_CHANNEL_ERROR_INVALID_TARGET,
	CHAT_CHANNEL_ERROR_EMPTY_MESSAGE,
	CHAT_CHANNEL_ERROR_MESSAGE_TOO_LONG,
	CHAT_CHANNEL_ERROR_QUEUE_FULL,
	CHAT_CHANNEL_ERROR_RATE_LIMITED,
	CHAT_CHANNEL_ERROR_COUNT
} chat_channel_error_t;

typedef struct {
	int max_clients;
	int queue_capacity;
	int rate_limit;
	int rate_window_ms;
} chat_channel_config_t;

typedef struct {
	uint64_t sequence;
	uint32_t sender;
	uint32_t target;
	chat_channel_t channel;
	uint32_t text_length;
	uint64_t recipients[CHAT_CHANNEL_RECIPIENT_WORDS];
	char text[CHAT_CHANNEL_MAX_MESSAGE + 1];
} chat_channel_message_t;

typedef struct {
	uint64_t accepted;
	uint64_t rejected;
	uint64_t rejected_reasons[CHAT_CHANNEL_ERROR_COUNT];
	uint32_t queued;
	uint32_t queue_high_watermark;
} chat_channel_stats_t;

typedef struct chat_channel_router_s chat_channel_router_t;

chat_channel_router_t *ChatChannel_Create(const chat_channel_config_t *config);
void ChatChannel_Destroy(chat_channel_router_t *router);

chat_channel_error_t ChatChannel_Join(chat_channel_router_t *router, uint32_t client,
	int team, int spectator);
chat_channel_error_t ChatChannel_Leave(chat_channel_router_t *router, uint32_t client);

chat_channel_error_t ChatChannel_SetChannel(chat_channel_router_t *router, uint32_t client,
	chat_channel_t channel);
chat_channel_error_t ChatChannel_GetChannel(chat_channel_router_t *router, uint32_t client,
	chat_channel_t *channel);

chat_channel_error_t ChatChannel_Send(chat_channel_router_t *router, uint32_t client,
	uint32_t target, const char *text, uint64_t now_ms);
chat_channel_error_t ChatChannel_SendOnChannel(chat_channel_router_t *router, uint32_t client,
	chat_channel_t channel, uint32_t target, const char *text, uint64_t now_ms);
chat_channel_error_t ChatChannel_SendNamed(chat_channel_router_t *router, uint32_t client,
	const char *channel_name, uint32_t target, const char *text, uint64_t now_ms);

int ChatChannel_Drain(chat_channel_router_t *router, chat_channel_message_t *messages,
	int max_messages);
int ChatChannel_Pending(chat_channel_router_t *router);

void ChatChannel_GetStats(chat_channel_router_t *router, chat_channel_stats_t *stats);

chat_channel_t ChatChannel_FromName(const char *name);
const char *ChatChannel_Name(chat_channel_t channel);

#ifdef __cplusplus
}
#endif

#endif
