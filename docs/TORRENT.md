# Delta Downloader - BitTorrent engine

A self-contained BitTorrent (v1) client module in C11 for Win32. The host engine drives one `TorSession` per job
through `src/torrent/torrent.h` only. Everything a peer, tracker, DHT node or `.torrent` file sends is treated as
hostile input. The module uses only Winsock2, WinHTTP, BCrypt (random numbers) and the Win32 file API; SHA-1 is a
small in-tree implementation (`util.c`), no third-party code is vendored.

## What is implemented

| Area | Status |
| --- | --- |
| Bencode decoder (depth 64, 1M node cap, overflow-checked integers, exact byte spans) | done |
| `.torrent` parsing, info-hash over the original bytes, v1 and hybrid, v2-only rejected with a clear message | done |
| Path sanitising (traversal, absolute paths, reserved device names, trailing dots, duplicates, length) | done |
| BEP 47 padding files (never created, never wanted, read as zeros) | done |
| Magnet links (hex and base32 `btih`, `dn`, `tr`, `x.pe`, `btmh`-only rejected) | done |
| Storage: sparse `.delta-part` files, rename on completion, 32-handle LRU, 64-bit offsets, skip scratch file | done |
| Resume record (atomic write, checksum) and full recheck when the record is missing | done |
| Free-space check, destination-exists refusal | done |
| HTTP/HTTPS trackers (WinHTTP, compact and dictionary peers, failure reason, intervals clamped 60..3600 s) | done (HTTPS not exercised, no TLS fixture) |
| UDP trackers (BEP 15, 15 s x 2^n retransmission, 3 tries, connection id re-use 60 s) | done |
| DHT (BEP 5): iterative `get_peers`, announce, routing table (512), node cache file, answers ping/find_node/get_peers | done |
| Peer wire (BEP 3), extension protocol (BEP 10), `ut_metadata` (BEP 9) fetch and serve, `ut_pex` receive (BEP 11) | done |
| Piece picker: random first four, rarest-first, finish partial pieces, endgame with `cancel` | done |
| Snub detection (30 s), adaptive pipeline 4..64, hash-failure handling, ban after two single-contributor failures | done |
| Choking: 3 best + 1 optimistic (30 s), rechoke every 10 s, immediate unchoke for the first interested peers | done |
| Rate limit hooks (`take_download` / `take_upload`) | done |
| Listener (shared accept thread, hand-over by info-hash), incoming and outgoing connections | done |
| Private torrents: no DHT, no PEX | done |
| Public API of `torrent.h` | done, header unchanged |

## File layout

```
src/torrent/torrent.h      public contract (unchanged)
src/torrent/tor_internal.h shared internal declarations (util, bencode, metainfo, storage, wire, tracker, dht, global)
src/torrent/session.h      private session / peer structures
src/torrent/util.c         SHA-1, random, string, path, file and address helpers
src/torrent/bencode.c      bounded bencode decoder
src/torrent/metainfo.c     torrent + magnet parsing, sanitising, tor_inspect
src/torrent/storage.c      file storage, handle cache, scratch file, sealing, purge
src/torrent/peerwire.c     wire message / extension / metadata message validation (pure functions, fuzzed)
src/torrent/tracker.c      tracker response parsers (fuzzed) and the per-tracker HTTP/UDP client thread
src/torrent/dht.c          DHT packet parser (fuzzed), node, searches, node cache
src/torrent/global.c       tor_global_init/shutdown, loopback switch, TCP listener, session registry
src/torrent/peer.c         connections, handshake, messages, picker, requests, uploads, choking
src/torrent/session.c      public API, worker thread, resume record, file accounting, metadata download
tests/torrent_harness.c    -> build\torrent-cli.exe
tests/torrent_fixture.py   torrent builder, seeder, HTTP/UDP trackers, fake DHT node
tests/run_torrent.py       the case runner; writes tests\torrent_results.json
tests/torrent_fuzz.c       -> build\torrent-fuzz.exe
tests/build_torrent_tests.ps1
```

Threads: one worker per started session (all peer I/O, hashing and disk I/O), one helper thread per tracker URL,
one accept thread (shared), one DHT thread (shared). Lock order: global lock -> session lock; tracker client lock ->
session lock; DHT lock -> session lock. No code calls into the DHT or a tracker while holding the session lock.

## Running the tests

```
powershell -File tests\build_torrent_tests.ps1       # builds build\torrent-cli.exe and build\torrent-fuzz.exe
set PYTHONIOENCODING=utf-8
python tests\run_torrent.py                          # all cases, writes tests\torrent_results.json
python tests\run_torrent.py resume corrupt           # only cases whose name contains one of the words
build\torrent-fuzz.exe 200000                        # iterations per target (default 200000, fixed seed)
```

Deterministic tests run on loopback with `DELTA_TOR_LOOPBACK=1`. `torrent-cli` usage:

```
torrent-cli STATE_DIR SAVE_DIR <file.torrent | magnet-uri | --resume>
            [--job N] [--stop-after-ms N] [--stop-after-bytes N] [--seed-ratio P] [--listen PORT]
            [--skip i,j,...] [--want i,j,...] [--peer host:port] [--limit-kbps N] [--purge] [--inspect]
```

`--stop-after-bytes` stops once that many *verified* bytes exist. `--want` selects files (used to test re-selecting
a skipped file). `--purge` ends with `tor_close_and_purge(session, 1)`. `--inspect` runs `tor_inspect` only and prints
the sanitized names. `--peer` uses the internal `tor_test_add_peer()` hook (declared in `tor_internal.h`, not in
`torrent.h`). The env var `DELTA_TOR_DHT_NODE=host:port` adds one extra DHT bootstrap node (used by the loopback DHT
test; it works in loopback mode where the real bootstrap hosts are never contacted).

## Measured results

Test suite (`tests\torrent_results.json`, 21 cases, all passing, about 50 s total): single file via HTTP tracker
(announce parameters and started/completed/stopped events checked), multi-file with Unicode names and BEP 47 padding,
file selection (skipped files are never created), re-selecting a skipped file, stop and resume (second run re-fetched
only the unverified remainder), recheck without a resume file, corrupt block detected and re-fetched, magnet via
`ut_metadata` with an HTTP tracker and with a UDP tracker, torrent with a UDP tracker, seeder disappearing and
returning, mid-transfer disconnect plus stall, destination exists refused (existing file untouched), malicious
torrents (traversal, absolute paths, reserved names sanitised and contained; 20 malformed torrents rejected), magnet
parsing, two `torrent-cli` instances (one seeding with the listener, one downloading), DHT discovery of a bare magnet
on loopback (fake DHT node), private torrent never touching the DHT, purge keeping verified files, seed ratio 0 against a slow tracker never publishing Seeding (and the seed-forever counterpart that must).

Fuzzer: 6,000,000 iterations (1,000,000 per target: bencode, metainfo, magnet, peer messages, tracker responses,
DHT packets), fixed seed, inputs placed against a `PAGE_NOACCESS` guard page (checked: a deliberate one-byte over-read
faults immediately), no crash, invariants (block ranges, counts, sizes) hold. Takes under 3 seconds.

Throughput on loopback against two Python seeders: 200 MiB in 5.1 s (about 41 MB/s, the Python seeders are the limit).

Real-network smoke test (Debian 13.7.0 amd64 netinst, 792,723,456 bytes, 3024 pieces of 256 KiB, run once on
2026-11-15, `--listen 0`, `tests\runs\torrent-smoke\run1.log` and `run2.log`):

* From the `.torrent`: tracker working (1/1), 12 to 35 peers connected, 501 candidate addresses, DHT lookup contacted
  36 nodes, 65 pieces (17,301,504 verified bytes) in about 8.5 s, 24.3 MB received including unfinished pieces.
* From the bare magnet `magnet:?xt=urn:btih:7acf8fb590b2060dd9c3146ef770169d593433b0`: no tracker, the DHT lookup
  (66 to 83 nodes contacted, 836 candidate addresses) found peers, `ut_metadata` delivered the info dictionary
  (SHA-1 verified against the hash) in about 10 s, then 65 pieces (17,039,360 verified bytes) by about 23 s. The
  synthesized `job-1.torrent` was written and `dht-nodes.dat` was saved on shutdown.
* In an earlier run of the first scenario, every one of the 65 verified pieces was re-hashed from the `.delta-part`
  file with an independent script and matched the torrent's piece hashes. The downloaded ISO data was deleted.

## Decisions where the specification was ambiguous

* **SHA-1** is implemented in `util.c` instead of calling BCrypt (faster, no handle management); BCrypt is used for
  random bytes.
* **First start** is "no `job-<id>.torrent` and no `job-<id>.resume` existed at `tor_open`". If the destination
  conflict check fails, the stored `.torrent` is deleted again so a retry cannot silently adopt the folder. A job that
  has state but no resume file (crash) runs a full recheck and adopts the data ("the job owns the folder").
* **TOR_FAILED vs warnings**: `tor_open` returns NULL for invalid metadata and for paths that cannot fit in
  `TOR_PATH_LEN - 32`. Destination conflict, disk full, write errors and insufficient free space fail the session.
  Network problems only set `TorStats.error` ("No peers found yet. Still searching trackers and DHT." after 20 s).
* **Injected / manual peers** (`tor_test_add_peer`) are retried every 2 s forever; discovered peers use exponential
  back-off (20 s doubling to 15 min) and are given up after 8 failures.
* **Resume wanted flags** apply unless the caller already called `tor_set_file_wanted` before the first start.
* **Picker** treats "all missing blocks requested" as endgame automatically (no separate mode flag).
* **Snubbed peers** keep their released requests so late data is still accepted, and may have one request at a time.
* **Public file list** (`tor_get_files`, `tor_set_file_wanted`) excludes padding files; indices are over the visible
  files in torrent order.
* **Piece map** cells use `have * 255 / pieces in cell`; fewer pieces than cells repeats pieces.
* A hostile peer advertising a wrong `metadata_size` first is overridden if no metadata piece arrived for 20 s.
* The tracker announce port is the listen port, or 6881 when not listening (so trackers do not see port 0).
* One shared listener: the first session that asks for a port binds it; later sessions reuse that listener.

## Honest limits

* IPv4 only. No uTP, no protocol encryption (MSE/PE), no BEP 6 fast extension, no `ut_pex` sending, no hole punching,
  no web seeds, no v2 / hybrid v2 data (hybrid torrents download through their v1 layout).
* DHT routing table is a flat bounded list ordered by use, not a bucketed Kademlia tree; `announce_peer` requests from
  other nodes are acknowledged but not stored (we are not a tracker). Announces are only sent when listening.
* HTTPS trackers use WinHTTP's default certificate validation and were not exercised by tests.
* A file path that is also a directory prefix of another file ("a" and "a\b") is not detected at parse time; it fails
  when the second file is created, with a Windows error message.
* A single peer that sent two corrupt pieces is banned for the session; if it is the only source the download then
  waits for other peers (specified behaviour).
* Before metadata is known only the first 64 `have` messages of a peer are remembered (its bitfield is kept in full).
* Resume data does not keep partially downloaded pieces: on restart unverified pieces are fetched again.
* The listener binds all interfaces in normal mode; Windows Firewall may prompt the first time.
