# Compound-fault convergence and ghost-hit suppression

## Problem

Packet loss, packet reordering and a reconnect can overlap.  The historical
usercmd path only used `serverTime` to decide whether a movement command was
old.  `serverTime` is a clock, not the identity of an input: a retransmitted
or replayed fire command can carry a newer timestamp and run again.  The same
replay can move a player twice, while a late command can be applied after
newer commands and leave the local prediction far away from the authoritative
position.  The visible symptom is a player who takes too long to settle and
fires a second "ghost" projectile from one input.

## Delivered design

### Stable command identity

- `usercmd_t.commandId` is assigned once in `CL_CreateCmd()` from a process
  global monotonic counter.  The counter deliberately survives
  `CL_ClearState()` and a reconnect, so every retransmit of an input carries
  the same identity.
- `MSG_WriteDeltaUsercmdKey()` encodes the id with one bit for the normal
  `+1` case, a 16-bit delta for a short reconnect gap, and a 32-bit absolute
  value otherwise.
- `q_idempotent.c` keeps a high-water mark and a 256-bit sliding window per
  client.  It classifies a command as `FIRST`, `DUPLICATE`, or `STALE`.
  Bitmap slots are indexed by distance from the high-water mark, so the
  window remains correct across 32-bit counter wrap.
- `SV_UserMove()` applies only strictly newer ids, records the id after the
  game think succeeds, and keeps the legacy `serverTime` path for old clients
  and bots (`commandId == 0`).
- If a packet is lost or reordered across packets, up to 64 newer commands are
  held in a sorted queue and drained when the missing id arrives.  A gap that
  survives 500 ms is skipped so the connection cannot freeze; the next
  authoritative snapshot corrects the position.
- `ClientThink()` in the game module has a second guard with
  `gclient_t.lastCommandId`, so a duplicate can never reach `FireWeapon()`.

### Reconnect continuity

- The client publishes a stable `cl_netsession` token in userinfo.  The token
  is generated once per process and does not change when reconnecting.
- While a dropped slot is still retained by the server, `SV_DirectConnect()`
  copies the idempotent window, the last usercmd and the last applied id into
  the reconnected slot when the session token matches.  A different session
  or a recycled `CS_FREE` slot starts from a clean window.
- During the reconnect grace period the client replays only unacknowledged
  inputs.  The server recognizes already applied ids and does not re-fire
  them.  Expired sessions produce a reset snapshot instead of silently
  replaying old movement against a new baseline.

### Authoritative reconciliation core

`code/qcommon/q_net_sync.[ch]` is an engine-independent core used to prove and
reuse the recovery rules:

- Every input has a session id, monotonic input sequence and client time.
- The server holds later inputs in a bounded reorder buffer and applies the
  contiguous prefix exactly once.
- Snapshots carry the highest contiguous applied input, authoritative
  position, the client's last acknowledged hit, and all hits produced since
  that acknowledgement.
- The client drops acknowledged inputs, adopts the snapshot position, and
  replays only unacknowledged inputs.  A hit id is delivered once even if it
  appears in several snapshots or after a reconnect.
- A disconnected session retains its position, input window and hit ring for
  a configurable grace period.  A new server epoch sends one reset snapshot,
  which makes an expired client discard stale input and restart its sequence.
- Every public entry point is serialized by a small atomic spinlock.  One
  server may therefore be shared by client worker threads while each client
  owns one context.

### Bandwidth

Production usercmd overhead is one bit for the common consecutive-id case;
the first command in a packet may use 34 bits (about 4.25 bytes).  This is
well inside the 1.2x budget for normal Q3 packets.

The standalone protocol additionally enforces a cumulative budget.  The
baseline model includes a 20-byte packet header and Q3-style command
redundancy.  A packet always includes the oldest missing input and the newest
input when a backlog exists.  This is important: retransmitting only the
oldest prefix gives each new command one transmission opportunity and lets a
lossy link build a permanent backlog.  The two-ended selection closes gaps
while giving fresh inputs the same redundancy as `cl_packetdup`.

## Verification

The standalone suite is `code/tools/net_sync_test.c`; the real message
encoder is checked by `code/tools/usercmd_roundtrip_test.c`.

Measured by the default CTest run:

| Check | Result |
|---|---:|
| 60% loss + reorder + disconnect/reconnect convergence | 1.20 s from fault start |
| Bandwidth, 120 s with loss/reorder/reconnect | 0.918x baseline |
| Typical 4-usercmd packet, commandId overhead | 82 vs 80 bytes (1.025x) |
| One simulated hour, 4 clients | 225,200 inputs/client, converged |
| Concurrent clients sharing one server | 8 threads, no race under TSan |
| Command-id encode/decode | +1, 16-bit and 32-bit forms round-trip |

Build and run:

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_CLIENT=OFF \
  -DBUILD_RENDERER_GL1=OFF \
  -DBUILD_RENDERER_GL2=OFF \
  -DBUILD_GAME_QVMS=OFF \
  -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The same suite is clean under AddressSanitizer, UndefinedBehaviorSanitizer and
ThreadSanitizer.

## Integration notes

- The authoritative server position remains the only recovery source.  Client
  prediction may be ahead while inputs are in flight, but a snapshot always
  resets to the server position and replays only unacknowledged input.
- Hits are server-produced events.  The client deduplicates by hit id and
  never manufactures a second hit from a replayed fire input.
- The reconnect grace should be shorter than the server zombie timeout so a
  resumed slot still exists when the client returns.  The default core grace
  is 5 seconds.
