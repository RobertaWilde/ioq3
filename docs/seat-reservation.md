# Seat reservation

The server keeps a seat table (seat -> occupant -> reservation expiry ->
state) with one seat per client slot. When a player disconnects, their
seat stays reserved for a while so a reconnect puts them back at their
original seat instead of losing it to someone else.

## Behavior

- **Reserved on disconnect**: a human client's seat is reserved for
  `sv_seatReserveTime` milliseconds, counted from the disconnect.
- **Reconnect priority**: a connecting client whose identity (`cl_guid`,
  falling back to IP address) matches a reserved seat gets that seat back,
  even when the room is otherwise full. Other players cannot take a
  reserved seat.
- **Timeout release**: once the reservation expires (valid while
  `now < expiry`), the seat becomes free for anyone.
- **Duplicate login**: a second login with the same account either
  replaces the old connection (default, the old one is dropped with
  "connected from another location" and the new login moves into the
  original seat) or is rejected, depending on `sv_seatLoginConflict`.
- **Owner closed seats**: `seatclose <n>` closes a seat (an occupant is
  dropped, no reservation is kept), `seatopen <n>` reopens it,
  `seatstatus` lists all seats. Closed seats are never handed out.

## Cvars

- `sv_seatReserveTime` (default 120000) - ms a seat is kept after a
  disconnect. 0 disables reservations.
- `sv_seatLoginConflict` (default 1) - 1: a new login replaces the old
  connection; 0: the new login is rejected while the account is online.

## Tests

The decision core (`code/server/sv_seat_core.c`) is dependency free and
has standalone tests including the 1000-seat performance gate
(entry decision must stay below 0.5 ms):

    cc -O2 -Wall -Wextra -o /tmp/test_sv_seat \
        code/tests/test_sv_seat.c code/server/sv_seat_core.c
    /tmp/test_sv_seat
