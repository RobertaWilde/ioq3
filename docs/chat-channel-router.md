# Chat Channel Router

`code/qcommon/chat_channel.h` exposes a fixed-capacity, thread-safe router for
public, team, private, and spectator chat. A chat service can call it directly
without depending on the Quake III game VM.

## API

- `ChatChannel_Create()` allocates a router. The queue capacity and per-sender
  rate limit are bounded by `CHAT_CHANNEL_MAX_QUEUE` and compile-time config.
- `ChatChannel_Join()` publishes a client's team and spectator state.
- `ChatChannel_SetChannel()` atomically changes that client's current channel.
- `ChatChannel_Send()` sends on the client's current channel.
- `ChatChannel_SendOnChannel()` sends on an explicit enum value.
- `ChatChannel_SendNamed()` accepts only the canonical names `public`, `team`,
  `private`, and `spectator`, plus the command aliases `say`, `say_team`,
  `tell`, `say_spec`, and `say_spectator`.
- `ChatChannel_Drain()` returns one atomic snapshot of accepted messages.
- `ChatChannel_GetStats()` reports accepted/rejected message counts, rejection
  reasons, current queue depth, and the queue high-water mark.

Every send validates the sender, channel enum, target, and text length while
holding the router lock. Valid messages receive a recipient bitmask snapshot
and are appended to the fixed FIFO queue in the same critical section. Queue
overflow and rate limiting return `CHAT_CHANNEL_ERROR_QUEUE_FULL` and
`CHAT_CHANNEL_ERROR_RATE_LIMITED`; malformed channels, empty text, and text over
150 bytes return their specific error codes. Rejections are also counted in
`chat_channel_stats_t`.

## Visibility

- Public messages are delivered to every joined client.
- Team messages are delivered only to non-spectators on the sender's team.
- Private messages are delivered only to the selected joined target.
- Spectator messages are sent only by spectators and delivered only to
  spectators.

The recipient mask is captured with the channel state in one lock acquisition,
so a concurrent channel switch affects later messages, never an already queued
message.

The in-game command layer uses the same channel boundaries. `say`, `say_team`,
`tell`, and `say_spec` are passed through an explicit mode whitelist; invalid
modes are rejected instead of falling back to public chat. Empty and oversized
messages, missing private targets, and unknown commands at intermission are
also rejected with a client-visible message.

## Verification

```sh
cc -std=c99 -Wall -Wextra -Werror -pedantic -pthread \
  tests/chat_channel_test.c code/qcommon/chat_channel.c -o chat_channel_test
./chat_channel_test

cc -std=c99 -O2 -pthread tests/chat_channel_bench.c \
  code/qcommon/chat_channel.c -o chat_channel_bench
./chat_channel_bench
```

The test suite covers channel isolation, forged channel identifiers, empty and
oversized messages, queue overflow, rate limiting, and 100 concurrent clients
that alternate channels while sending. The benchmark compares the queued
router against the previous per-recipient formatting loop and fails if routing
is slower than 1.05x.
