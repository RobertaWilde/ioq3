# Spectator Free-Camera Visibility Boundary

## Problem

A free spectator can move the camera outside the compiled world bounds.  The
snapshot culler otherwise falls back to BSP leaf/PVS data for an exterior
viewpoint, which can retain player and item entity states from across the map.
Those entity states are authoritative gameplay information and must not reach
a spectator when the camera has left the arena boundary.

## Rules

- The server builds every client snapshot in `code/server/sv_snapshot.c`.
- Free spectators are identified from the transmitted player state:
  `PERS_TEAM == TEAM_SPECTATOR`, no `PMF_FOLLOW`, and `pm_type` is
  `PM_SPECTATOR` or `PM_NOCLIP`.
- The eye position is `ps->origin` plus `ps->viewheight`, matching the normal
  snapshot viewpoint.
- The boundary is the loaded world model bounds returned by
  `CM_ModelBounds(CM_InlineModel(0), ...)`.  These bounds already receive the
  loader's one-unit expansion.
- When the free-camera eye is outside those bounds, map-local entities are
  removed from that client's snapshot before area/PVS testing.  The normal
  delta path sends removals for entities present in the previous snapshot.
- Entities with `SVF_BROADCAST` keep their existing global protocol-event
  delivery rule.  Player units, pickups, and other map-local entities do not
  bypass the boundary.
- Following a player or using scoreboard/frozen spectator views retains the
  previous viewpoint rules; following uses the followed player's player state.
- The existing area connectivity and compacted entity cluster/PVS tests remain
  unchanged for viewpoints inside the world.  The cluster test is centralized
  in `code/server/sv_spectator_visibility.h`.

This is server-side enforcement, so a modified client cannot restore entity
states that the server omitted from the snapshot.

## Performance

The boundary decision is computed once per snapshot and is an O(1) three-axis
bounds test.  The per-entity hot path keeps the same area and PVS access
pattern as the historical culler; an out-of-bounds free spectator rejects
map-local entities before the more expensive area/cluster checks.

The standalone test compares the historical culling sequence with the new
helper-based sequence for 100 viewers and 1024 entities.  It also checks
output equivalence for valid inside viewpoints and verifies that 100
out-of-bounds viewers receive only the broadcast entity in the synthetic
scene.

Run the standalone checks:

```sh
./tests/run_spectator_visibility_tests.sh
```

The script builds and runs both the policy/performance test and
`tests/sv_snapshot_integration_test.c`.  The latter includes the real
`code/server/sv_snapshot.c` translation unit with minimal engine/CM stubs and
calls `SV_BuildClientSnapshot()` for inside and outside free-camera viewpoints.
It verifies that an inside snapshot contains the expected map-local entities
and that an outside snapshot contains only the explicit broadcast entity in the
synthetic scene.

Or build the CTest target:

```sh
cmake -S . -B build-spectator-tests \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SPECTATOR_VISIBILITY_TESTS=ON \
  -DBUILD_SERVER=OFF \
  -DBUILD_CLIENT=OFF \
  -DBUILD_RENDERER_GL1=OFF \
  -DBUILD_RENDERER_GL2=OFF \
  -DBUILD_GAME_LIBRARIES=OFF \
  -DBUILD_GAME_QVMS=OFF
cmake --build build-spectator-tests --parallel
ctest --test-dir build-spectator-tests --output-on-failure
```

CTest registers both `spectator_visibility` and `sv_snapshot_integration`.
