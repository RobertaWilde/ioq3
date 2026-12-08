# Join Entity Creation Order

## Problem

When a new player enters a room, the first client snapshot contains a whole
batch of units, weapons/projectiles, and one-shot hit events. The protocol
orders entity states by entity number for delta compression, but gameplay
references are not always ordered by that number in the conceptual creation
dependency graph. A client could therefore activate or fire an event for a
bullet before the referenced gun, shooter, or hit unit had been initialized.
Retransmitted join batches also need an idempotent creation ledger so a packet
retry cannot create the same entity twice.

## Implementation

The shared, dependency-free helper is
`code/qcommon/entity_creation_order.h`. It provides:

- `entity_creation_node_t`: one batch entity and its deduplicated references.
- `EntityCreationOrder_CollectStateReferences()`: extracts the entity-number
  fields encoded with `GENTITYNUM_BITS` by `MSG_WriteDeltaEntity()`:
  `otherEntityNum`, `otherEntityNum2`, and `groundEntityNum`.
- `EntityCreationOrder_PlanNodes()` / `EntityCreationOrder_BuildStates()`:
  builds the intra-batch dependency graph and returns a stable topological
  order. Ready nodes are selected by ascending entity number using a min-heap,
  giving deterministic output while preserving dependencies.
- Status handling for invalid numbers, duplicate entity numbers, and dependency
  cycles. The cgame integration falls back to the original numeric stream order
  if a batch cannot be topologically ordered, so a malformed or cyclic batch
  cannot drop the first snapshot.
- `EntityCreationOrder_ValidateBatchReferences()`: strict room-manifest check
  for tests and future join-manifest tooling.
- `entity_creation_ledger_t` and `EntityCreationOrder_ApplyStates()`: a
  generation-scoped creation ledger. The first claim creates an entity; a
  repeated claim is counted as a duplicate attempt and does not invoke the
  creation callback again.

The network wire format and delta-compression merge rules are unchanged. The
ordering is applied on the cgame client when a snapshot becomes the initial
snapshot:

1. Build the dependency-safe index order for `snap->entities`.
2. Copy and reset every `centity_t` in that order.
3. Build the solid-entity list after the complete state table is populated.
4. Run `CG_CheckEvents()` in the same dependency order.

`CG_TransitionSnapshot()` uses the same planner for later snapshot transitions,
so newly appearing entities and their events follow the same rule.

References to `ENTITYNUM_NONE`, `ENTITYNUM_WORLD`, negative values, the entity
itself, and entities outside the current batch are not treated as missing
intra-batch dependencies. Engine world slots are already available; an entity
outside a visible snapshot is handled by the existing client validity checks
and effect fallbacks.

## Fifty-Player Join Burst

`tests/entity_creation_order_test.c` constructs a shuffled 150-entity room for
each of 50 independent join sessions:

- 50 player units numbered `0..49`.
- 50 gun/weapon entities numbered `100..149`, each referencing its unit.
- 50 bullet entities numbered `200..249`, each referencing its gun and hit unit.

The input order is deterministically shuffled so bullets arrive before their
dependencies. The test verifies:

- All `50 * 150 = 7500` entities are claimed and created once.
- The callback sequence matches the planner order.
- Every intra-batch reference appears earlier in the creation sequence.
- Replaying the same batch against the same ledger does not call the creation
  callback again; each replay claim is recorded as a duplicate.
- Boundary cases cover an empty batch, invalid batch size/number, duplicate
  IDs, a two-node cycle, self references, engine special slots, and a missing
  strict reference.

## Performance

The planner uses O(N + E log N) time and no dynamic allocation for the fixed
256-entity snapshot capacity. The standalone benchmark compares the legacy
direct batch copy/sync pass with the ordered planner and the same copy and
per-entity initialization/checksum work for 50 joins of 150 entities. It uses
thread CPU time and repeats each measured sample eight times to reduce
scheduling noise. Repeated optimized builds measured median ordered/legacy
ratios from about `1.02` to `1.08`, below the required `1.10` limit. The test
asserts the median ratio with a small timing epsilon and an absolute budget.

Run the focused checks:

```sh
./tests/run_entity_creation_order_tests.sh
```

Or use CTest with the minimal test-only configuration:

```sh
cmake -S . -B build-entity-tests \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_ENTITY_ORDER_TESTS=ON \
  -DBUILD_SERVER=OFF \
  -DBUILD_CLIENT=OFF \
  -DBUILD_RENDERER_GL1=OFF \
  -DBUILD_RENDERER_GL2=OFF \
  -DBUILD_GAME_LIBRARIES=OFF \
  -DBUILD_GAME_QVMS=OFF
cmake --build build-entity-tests --parallel
ctest --test-dir build-entity-tests --output-on-failure
```

The runner also performs a strict syntax compile of
`code/cgame/cg_snapshot.c`. The native `cgame.so` and QVM `cgame.qvm` targets
were both built successfully with the integrated header.
