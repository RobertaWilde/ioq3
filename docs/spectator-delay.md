# Spectator delay playback

ioquake3 spectators can now render a buffered, delayed view of the server
timeline.  Chat and other reliable server commands are executed while the
client game processes snapshots, so they follow the delayed timeline too.

## Controls

- `cl_spectatorDelay` (archive, default `2000`): target delay in milliseconds.
  `0` disables delayed playback and uses the normal live client path.
  Values are clamped to 0..5000 ms.
- `spectatordelay <ms>`: set the target delay.
- `spectatordelay stats`: print target delay, current buffer, playback speed,
  current/min/max deviation and underrun/overrun counters.
- `spectatordelay reset`: reset the current playback session and statistics.
- `cl_spectatorDelayStats 1`: print statistics once per second.

## Playback state

Each client keeps a `spectatorDelaySession_t` containing:

- session active flag
- target delay
- current buffered delay
- playback speed
- playhead/source timeline positions
- delay deviation statistics

The session starts in a priming state and holds the playhead until the target
buffer is available.  After that:

- buffer below target: playback slows down to rebuild history;
- buffer too low to render safely: playback waits for more snapshots;
- buffer above target: playback runs up to 2x until it catches up;
- source timeline paused: playback freezes and preserves the buffered delay;
- target delay changed to 0: playback jumps to the live source timeline.

The client keeps 256 snapshots for delayed playback while the network delta
window remains at `PACKET_BACKUP`.  Reliable server command text is retained in
a larger client-side history so delayed chat/event commands do not cycle out
before the cgame reaches the corresponding snapshot.

## Performance

`SpectatorDelay_AdvanceAll` updates all sessions with constant work per
session.  The `BUILD_TESTS=ON` target schedules 64 independent sessions and
checks that a frame stays below 0.5 ms.
