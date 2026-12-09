# Server-side consumable item validation

`code/server/sv_item_consume.[ch]` provides the reusable transaction engine.
`code/server/sv_item_consume_server.[ch]` connects it to Quake 3 holdable use
commands.

## Contract

Every accepted use has one of two outcomes:

- `SV_ItemConsume_Authorize()` reserves the quantity and returns a one-shot
  ticket. The caller applies the effect and then calls
  `SV_ItemConsume_Commit()`.
- `SV_ItemConsume_Rollback()` releases the reservation if the effect was not
  applied.

`SV_ItemConsume_Use()` combines authorization and commit for effects that
cannot fail after authorization.

Stock is never reduced by authorization alone. This keeps
`available_stock = stock - reserved` non-negative while the effect is being
applied, and makes commit/rollback idempotent: an old or already completed
ticket is rejected.

## Validation

Requests are rejected, without modifying stock or transaction state, when any
of the following is true:

- the request, session token, player, item, protocol version, or reserved
  fields are invalid;
- quantity is zero, negative, or above `SV_ITEMCONS_MAX_QUANTITY`;
- timestamp is negative, too far in the future, or newer requests have already
  been seen;
- request sequence is equal to or older than the last accepted sequence
  (replay);
- the per-player pending transaction count is at
  `SV_ITEMCONS_MAX_PENDING`;
- available stock is insufficient;
- the ticket is invalid, stale, already committed, or already rolled back.

Each rejection increments per-player and global counters and writes a
fixed-size per-player audit record. Invalid player IDs are recorded in a
global audit ring. No request processing allocates memory.

## Concurrency and flood behavior

- Player state is protected by 64 striped locks, so different players do not
  share a lock in the common case.
- Pending transactions use a fixed array per player. A player can never queue
  more than `SV_ITEMCONS_MAX_PENDING` reservations.
- Audit storage and transaction storage are fixed-size. A malformed or replay
  flood cannot grow memory.
- Audit writes happen only for rejections; successful uses pay O(1) work for
  counters and the transaction update.
- The implementation uses atomic counters for aggregate statistics and fixed
  storage for all per-player state, so 100 concurrent players do not race on
  inventory or rollback state.

## Quake 3 integration

`ClientThink_real()` in `code/game/g_active.c` calls the engine trap
`trap_ItemConsumeBegin()` immediately before `Pmove()`. If authorization fails,
the holdable-use button is removed from that command, so the game cannot apply
the effect. After `Pmove()`, the game compares
`STAT_HOLDABLE_ITEM` before and after the move:

- changed: the item was consumed, so the trap commits the ticket;
- unchanged: the move did not consume the item, so the trap rolls the ticket
  back.

This ordering also covers `g_synchronousClients 1`; authorization happens at
the point where the game actually executes the move, not when the command is
first received.

The engine wrapper binds a new session token to each client when it enters the
world or a map restarts. On disconnect, any outstanding transaction is rolled
back, rejection counters are written to the server console, and player state is
cleared.

## Observability

Operators can inspect counters while the server is running:

```
sv_itemconsume
sv_itemconsume <client number>
```

The first form prints global authorization, commit, rollback, rejection, and
pending totals. The second form prints the player's totals and the most recent
rejection audit entries with sequence, item, quantity, timestamp, and reason.

The reusable API also exposes `SV_ItemConsume_GetStats()`,
`SV_ItemConsume_GetGlobalStats()`, and `SV_ItemConsume_GetAudit()` for
integration into a different server or monitoring adapter.

## Tests

The CTest target exercises single use, consecutive use, transactional
commit/rollback, replay, forged fields, negative and oversized quantities,
timestamp reversal, pending limits, stock conflicts, 100 concurrent players,
and same-player contention:

```
cmake -S . -B build -DBUILD_CLIENT=OFF -DBUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```
