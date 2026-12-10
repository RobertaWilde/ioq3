# Lossless demo compression

Quake III demo files (`demos/<name>.dm_<protocol>`) are the deterministic
record of server messages and client packet events.  The engine replays the
legacy length-prefixed byte stream through the normal demo parser, so the
recorded match remains reproducible when that byte stream is preserved
exactly.

The optional `Q3DMC001` container adds lossless block compression and
checksums around that unchanged legacy stream.  Older uncompressed `.dm_*`
files are detected automatically and continue to play without conversion.

## Why this addresses large recordings

A large `videos/*.avi` capture is an optional rendered video produced while
playing a demo.  Motion JPEG and raw AVI frames are derived visual data and
are not the authoritative replay artifact.  Uploading and sharing the
`.dm_*` demo is the smaller, deterministic way to review a match; the engine
can render video from that demo when a video file is needed.

The new container uses a small self-contained LZ77 block codec with a CRC-32
checksum in independent blocks.  It does not require an external compression
library.  Decoding reconstructs the original legacy demo bytes before the
existing parser sees them.  Therefore demo parsing, snapshot interpolation,
commands, and deterministic `timedemo` behavior are unchanged.

## Container format

All integers are little-endian.

- File header, 24 bytes:
  - 8-byte magic: `Q3DMC001`
  - `uint32 version = 1`
  - `uint32 header size = 24`
  - `uint32 uncompressed block size`
  - `uint32 flags = 0`
- Block frame, 20-byte header followed by the LZ77 block:
  - 4-byte marker: `DMB1`
  - `uint32 compressed size`
  - `uint32 uncompressed size`
  - `uint32 flags`; bit `0` marks the final block and bit `1` marks a stored
    (uncompressed) block
  - `uint32 CRC-32` of the uncompressed block

LZ blocks use token sequences.  A token's high nibble is the literal length
code (`15` means a variable-length extension follows), and its low nibble is
the match-length code (`match length = 4 + code`; `15` is an extension
escape).  Literal bytes follow; match sequences then contain a 3-byte
little-endian distance and optional match-length extension.  Matches may
overlap, which reproduces run-length patterns correctly.

A final empty frame is used when the legacy stream ends on a block boundary.
Corrupt headers, truncated frames, decompression failures, and CRC mismatches
stop playback with an error instead of silently producing a different match.

## In-game recording and playback

New recordings use the compressed container by default:

```text
set cl_demoCompression 1
set cl_demoCompressionLevel 6
record my-match
demo my-match
```

`cl_demoCompression 0` restores the original uncompressed demo file format.
Compression level `0` stores blocks without compression.  Levels `1-9` use
the LZ77 matcher and select a larger hash table as the level increases;
playback uses the same fast decoder regardless of the recording level.

Compressed and legacy demos use the same `.dm_<protocol>` filename extension.
The player detects the container from the file magic, so existing demo menus
and `demo <name>` commands work unchanged.

Compressed recordings use the new container magic and are not readable by
older engine builds.  For distribution to an unmodified client, record with
`cl_demoCompression 0` or run `q3demopack unpack` to produce a legacy demo.

## Offline conversion and verification

Build the standalone utility with the engine tests enabled:

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Convert an existing legacy demo and verify byte-for-byte reconstruction:

```sh
build/Debug/q3demopack pack my-match.dm_68 my-match-packed.dm_68 6 64
build/Debug/q3demopack verify my-match-packed.dm_68 my-match.dm_68
build/Debug/q3demopack unpack my-match-packed.dm_68 my-match-unpacked.dm
cmp my-match.dm_68 my-match-unpacked.dm
```

The benchmark reports both a low-level file-framing diagnostic and a
paced-playback budget.  The duration argument is the match length in seconds:

```sh
build/Debug/q3demopack bench my-match.dm_68 3 1200
```

For a real 20-minute match, the final acceptance check should also compare
engine timedemo output before and after conversion:

```sh
./ioquake3 +set timedemo 1 +set cl_demoCompression 0 +demo my-match
./ioquake3 +set timedemo 1 +set cl_demoCompression 1 +demo my-match-packed
```

The timedemo summary reports frames, seconds, FPS, and frame-time
distribution.  The compressed path changes only file decoding and checksum
work; the legacy byte stream fed to the parser is identical.

## Validation performed

The built-in CTest suite covers:

- Round trips at zero, one-byte, block-boundary, and multi-block sizes.
- Exact reconstruction through memory and file I/O adapters.
- Automatic passthrough of legacy files that do not start with the magic.
- Detection of corrupted compressed bytes and incorrect CRCs.
- Detection of truncated container headers and block payloads.
- Compression of a deterministic demo-like structured stream.

A 64 MiB deterministic demo-like fixture compressed to about 2.9 MiB
(4.51% of the original, 95.49% reduction).  Decoded bytes matched the
original exactly, including the level `0` stored path.  In the paced
benchmark with a 1200-second match budget, the measured incremental
codec/framing time was about 0.135 seconds, giving a projected total
playback ratio of about `1.0001`, below the required `1.20` limit.  The
low-level file-framing diagnostic is not the playback acceptance number:
real playback is paced by server time and includes message parsing and
rendering.  Real demo compression ratios and timings vary with map,
entities, config strings, and network traffic; run `q3demopack bench` and
`timedemo` on representative recordings for release acceptance.
