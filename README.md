# NASDAQ ITCH 5.0 Market Data Feed Handler (C++17)

A low-latency market data feed handler for NASDAQ TotalView-ITCH 5.0. It
receives MoldUDP64 packets over UDP multicast, detects sequence gaps,
decodes the binary ITCH protocol, and maintains full-depth order books for
every symbol from order-level (market-by-order) events.

The same components replay NASDAQ's historical ITCH files, so you can run
it against a real trading day.

```
  exchange (simulated)               feed handler
 ┌──────────────────┐   UDP     ┌───────────────────────────────────────────┐
 │  mold_publisher  │ ────────► │ recv → MoldUDP64 → sequence → ITCH decode │
 │  ITCH file →     │ multicast │        header      tracker    (zero-copy) │
 │  MoldUDP64 pkts  │           │                      │            │       │
 └──────────────────┘           │                gap detection      ▼       │
                                │                          order store (hash)│
                                │                                 │         │
                                │                    per-symbol L2 books    │
                                └───────────────────────────────────────────┘
```

## What it does

- **ITCH 5.0 decoder.** Fixed-offset, big-endian decoding straight from the
  receive buffer. Handles Add (A/F), Execute (E/C), Cancel (X), Delete (D),
  Replace (U), Trade (P), System Event (S) and Stock Directory (R). Every
  other ITCH 5.0 type is length-validated and skipped. Unknown or truncated
  messages are counted, never crash the handler.
- **MoldUDP64.** Packet decoding, heartbeat and end-of-session handling.
- **Sequence tracking.** Detects gaps, duplicates and partially overlapping
  packets; supports joining mid-session.
- **Order store.** Open-addressing hash table for millions of live orders,
  with no allocation after startup.
- **Books.** Aggregated price levels per symbol, indexed by stock locate.
- **Integrity counters.** Unknown order refs, duplicate refs, missing price
  levels and table overflow are all counted, so data problems are visible.
- **Tooling.** Synthetic ITCH generator, file replay benchmark, UDP
  multicast publisher (with deliberate packet drop) and live receiver.
- 16 unit tests (274 checks), clean under AddressSanitizer and UBSan,
  including a randomised test of the hash table against `std::unordered_map`.

## Build and run

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/feed_tests
```

**Replay a file:**

```bash
./build/itch_gen day.itch 30000000 1000          # 30M messages, 1000 symbols
./build/itch_replay day.itch --symbol AAPL
```

**Live multicast** (two terminals; receiver first):

```bash
./build/feed_receiver 239.1.1.1 30001 --symbol AAPL
./build/mold_publisher day.itch 239.1.1.1 30001 --rate 100000

# simulate 1% packet loss to see gap detection
./build/mold_publisher day.itch 239.1.1.1 30001 --rate 100000 --drop 1
```

Use `--iface <ip>` on both sides to pick the network interface, and
`--busy-poll` on the receiver to spin on a non-blocking socket instead of
sleeping in `recv()`. For stable numbers, pin each process to its own
core: `taskset -c 2 ./build/feed_receiver ...`.

**Real NASDAQ data.** NASDAQ publishes sample full-day ITCH 5.0 files
(search for "NASDAQ ITCH 5.0 sample data", hosted on emi.nasdaq.com). They
are gzipped, 3-8 GB each:

```bash
gunzip 01302019.NASDAQ_ITCH50.gz
./build/itch_replay 01302019.NASDAQ_ITCH50 --symbol AAPL --orders 16000000
```

## Results

Measured in a shared single-core VM; re-run on your own hardware before
quoting these numbers.

**File replay**, 30M synthetic messages (966 MB), 1000 symbols, ~900K live orders:

| Stage | Throughput | Per message |
|---|---|---|
| Decode only | 80 M msgs/s (2.6 GB/s) | 12.5 ns |
| Decode + order store + books | 8-10 M msgs/s | 100-124 ns |

Integrity counters all zero: every execute, cancel, delete and replace
matched a known order and price level.

**Order table sizing** (same file): a table sized close to the live order
count is ~20% faster than an oversized one, despite longer probe chains,
because more of it stays in CPU cache and the TLB.

| Table capacity | ns/msg |
|---|---|
| 2M slots (~48 MB) | 100 |
| 8M slots (~200 MB) | 116 |
| 32M slots (~800 MB) | 121 |

**Live multicast**, 2M messages over loopback: zero gaps, p50 4.6 µs per
packet (~44 messages per packet, so ~105 ns per message). With `--drop 1`,
every missing range is reported, and `unknownOrder` rises after gaps
because executes arrive for orders whose adds were lost: the books are
stale, exactly as expected.

## Design decisions

### Decoding: fixed offsets, `memcpy` + `bswap`
ITCH is big-endian; x86 is little-endian. Fields are read with
`memcpy` into a native integer and `__builtin_bswap`, which compiles to a
single `movbe`/`bswap`. Casting the buffer to a `#pragma pack` struct is
the common shortcut, but it's undefined behaviour (strict aliasing,
misalignment) and still needs byte swapping per field.

### Compile-time dispatch
`parseMessage<Handler>` calls handler methods directly; handlers inherit
no-op defaults from `HandlerBase`. No virtual calls, so decode and book
update inline into one tight loop. The decode-only pass at ~12 ns/msg
shows the decoder is not the bottleneck.

### Stock locate as a direct array index
Every ITCH message carries a 16-bit "stock locate" assigned in that day's
Stock Directory messages. Books live in a 65536-entry array indexed by it,
so finding a symbol's book is one array access. No string hashing on the
hot path.

### Order store: open addressing, linear probing, backward-shift delete
Execute/cancel/delete/replace messages only carry the order reference
number; side, price and symbol come from looking up the original add. With
millions of live orders this lookup is the hottest part of the system.

- `std::unordered_map` allocates a node per insert and chases a pointer per
  lookup.
- Here: one preallocated flat array of 24-byte records, Fibonacci hashing
  (spreads sequential refs well), linear probing (adjacent slots share a
  cache line), max 75% load.
- Deletion uses backward shift instead of tombstones. Tombstones accumulate
  over a trading day with hundreds of millions of deletes, and lengthen
  every probe chain.

### Books: sorted vector, best price at the back
Market data activity concentrates at the top of book. Each side is a
sorted `std::vector<Level>` with the best price at the back, searched from
the back, so the common case touches one or two contiguous elements.
Unlike a flat price-indexed array (used in the matching engine project),
this needs no fixed price range: one feed carries symbols priced from
fractions of a dollar to hundreds of thousands of dollars.

### Gap handling
UDP gives no delivery guarantee. The tracker distinguishes in-order,
gap, duplicate and overlap cases, and heartbeats (which carry the next
expected sequence) can reveal a gap even when no data arrives.

This project logs gaps and keeps going. A production handler would:

1. Buffer subsequent packets.
2. Request the missing range from the exchange's MoldUDP64 re-request
   server, or arbitrate between the redundant A/B multicast feeds most
   exchanges publish.
3. Mark affected books stale (or resync from a snapshot) until recovered,
   and stop strategies from trading on them.

### `mmap` for files
A full ITCH day is 5-10 GB. `mmap` lets the parser walk the file as one
byte array, avoids copying through `read()` buffers, and lets the kernel
do readahead (`MADV_SEQUENTIAL`).

## Interview questions to prepare for

- Why `memcpy` instead of casting to a packed struct?
- How do you find the book for a message in O(1)? What if the exchange
  didn't provide a locate code?
- Walk through backward-shift deletion. Why not tombstones?
- Why is a smaller hash table faster here? What are TLB misses? Would huge
  pages help?
- What happens on a gap? How do A/B feed arbitration and retransmission
  work? When is a book safe to trade on again?
- Where does per-packet latency come from, and where is the tail from?
- How would you get the data to the strategy thread? (lock-free SPSC
  queue, ideally publishing only top-of-book changes)
- What would kernel bypass (Solarflare ef_vi / OpenOnload, DPDK) change,
  and why do HFT firms use it?
- How would you measure true wire-to-book latency? (NIC hardware
  timestamps)
- Why is UDP multicast used for market data instead of TCP?

## Extensions (do these yourself; they make the best interview stories)

1. **Run a real NASDAQ file** and report real throughput and the busiest
   symbols of the day.
2. **A/B feed arbitration.** Receive two identical multicast groups and
   take each sequence number from whichever arrives first.
3. **Gap recovery.** Buffer packets after a gap and implement a MoldUDP64
   re-request (request packet = session + sequence + count).
4. **BBO publishing.** Detect top-of-book changes and push them to a
   strategy thread through a lock-free SPSC ring buffer.
5. **Huge pages** for the order store (`madvise(MADV_HUGEPAGE)` or
   `mmap(MAP_HUGETLB)`) and measure the TLB-miss reduction with
   `perf stat -e dTLB-load-misses`.
6. **`recvmmsg`** to receive many packets per system call.
7. **Prefetching.** In file replay, `__builtin_prefetch` the order slot for
   message N+k while processing message N.

## Project layout

```
include/feed/endian.hpp        big-endian load/store
include/feed/itch.hpp          ITCH 5.0 message structs and decoder
include/feed/itch_encode.hpp   ITCH encoders (generator and tests only)
include/feed/framing.hpp       file framing, MoldUDP64, sequence tracker
include/feed/order_store.hpp   open-addressing order hash table
include/feed/book.hpp          per-symbol price-level book
include/feed/feed_handler.hpp  applies ITCH events to the books
include/feed/mapped_file.hpp   mmap wrapper
tools/itch_gen.cpp             synthetic ITCH file generator
tools/itch_replay.cpp          file replay and benchmark
tools/mold_publisher.cpp       exchange simulator (UDP multicast)
tools/feed_receiver.cpp        live feed handler
tools/net.hpp                  socket setup
tests/test_feed.cpp            unit tests
```
