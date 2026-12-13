# ac evo server-list ping pacing

## what the game does now

the latest ac evo update added **native pacing** for the server-browser UDP pings,
and it is controlled by google-gflags variables baked into `AssettoCorsaEVO.exe`:

| flag | default | meaning |
| --- | --- | --- |
| `lobby_ping_batch_size` | `25` | pings sent before a delay |
| `lobby_ping_batch_delay_ms` | `10` | delay after each batch, in ms |
| `lobby_ping_group_target_ips` | `true` | collapse servers that share an IP |
| `lobby_ping_batch_artificial_paket_payload` | `0` | extra zero bytes appended to the ping |

the ping itself is unchanged: a `10`-byte UDP datagram that starts with `05 00`
followed by an 8-byte shared token, plus any configured padding.

the send loop is, in effect:

```text
send batch_size pings
wait batch_delay_ms
repeat
```

with the defaults that is `25 / 10 ms` = **2500 pings/second**. the code reads
both variables directly from memory on every batch, so they can be changed while
the game is running.

## why the old version "stopped working"

the old tool hooked `ws2_32!sendto` and re-paced the old unpaced fan-out
(~36 000 packets/second) at `25 datagrams / 10 ms`.

after the update the game already sends `25 / 10 ms`. so the old shim:

- still installs, still logs, still matches the `05 00` packet;
- receives packets that are **already spaced out**, and forwards them immediately;
- therefore **cannot make the rate any slower than the game's own 2500/s**.

in other words the shim was absorbed by the game. it looks like it "does nothing"
because it now genuinely does nothing useful. if 2500 pings/second is still too
fast for your router or ISP, the old shim had no way to help.

## what this version does

instead of hooking sockets, it writes the game's own pacing variables, so you get
an exact, game-native pings/second rate:

- locates the gflags variables by scanning the exe's registration stubs
  (no hardcoded addresses, so it survives normal game updates);
- writes `lobby_ping_batch_size` and `lobby_ping_batch_delay_ms`;
- optionally writes `lobby_ping_batch_artificial_paket_payload` and
  `lobby_ping_group_target_ips`;
- falls back to the original `sendto` IAT shim on builds that do not have the
  native flags (older versions).

rate is simply:

```text
pings/second = batch_size * 1000 / batch_delay_ms
```

## configuration

on the first inject the dll creates `udp_pacer.ini` next to itself with sane
defaults (or drops `acevo-udp-pacer.ini` in `%TEMP%` if its own folder is
read-only):

```ini
# 2500 = game default, 1500 = mild, 1000 = default here, 500 = aggressive
rate=1000

mode=auto
```

edit the file and **save while the game is running** — the dll watches it and
applies the new rate within about a second. no restart, no re-inject.

| key | meaning |
| --- | --- |
| `rate` | target pings/second (takes precedence over `batch_delay_ms`) |
| `batch_size` | pings per batch, default `25` |
| `batch_delay_ms` | delay after each batch |
| `mode` | `auto` (native flags if present, else hook), `native`, or `hook` |
| `artificial_payload` | extra zero bytes per ping, `0` = plain 10-byte packet |
| `group_target_ips` | collapse servers sharing an IP, `1`/`0` |

`rate` = `batch_size * 1000 / batch_delay_ms`. examples:

| pings/second | batch_size | batch_delay_ms |
| --- | --- | --- |
| 2500 (game default) | 25 | 10 |
| 1500 | 25 | 17 |
| 1000 (tool default) | 25 | 25 |
| 500 | 25 | 50 |
| 250 | 25 | 100 |

## build

requirements: windows x64, visual studio 2022 build tools or community with the
`desktop development with c++` workload.

1. extract this folder somewhere writable.
2. double-click `build.bat`.
3. wait for `build succeeded`.

it creates:

```text
udp_pacer.dll
injector.exe
```

## how to use it

1. start ac evo normally (through steam) and wait until you reach the main menu.
2. double-click `inject.bat` (this also creates `udp_pacer.ini` with a default
   rate of 1000 pings/second).
3. open the multiplayer server browser.
4. click refresh.
5. optional: edit `udp_pacer.ini` and save; the new rate is applied within about
   a second, without restarting the game.

run `inject.bat` at the same privilege level as the game. inject once per game
launch; restart the game to undo it.

## checking that it worked

the dll writes a log here:

```text
%temp%\acevo-udp-pacer.log
```

a successful run looks like:

```text
created default config: C:\...\udp_pacer.ini
using config: C:\...\udp_pacer.ini
found lobby_ping_batch_size @ 0x... (now 25)
found lobby_ping_batch_delay_ms @ 0x... (now 10)
found lobby_ping_batch_artificial_paket_payload @ 0x... (now 0)
found lobby_ping_group_target_ips @ 0x... (now 1)
native pacing set: 25 pings / 25 ms (~1000 pings/s)
edit udp_pacer.ini and save to change the rate; no restart needed

... after you edit the file ...
config reloaded: 25 pings / 50 ms (~500 pings/s)
```

if the flags are missing (older build), the log says so and the dll falls back to:

```text
IAT hook installed for WS2_32!sendto
worker started; pacing 25 query datagrams / 25 ms
```

## notes on the timeout

the first pass has to finish inside the game's initial timeout, which is about
**1.2 s**. with `N` servers you want:

```text
N / pings_per_second < 1.2
```

for a 900-server list that is about 750 pings/second minimum. the game re-pings
unresponsive servers afterwards, so a slower first pass still fills the list,
just later. if a rate is too slow for a very large list, raise it a little.

## notes

- this is an experimental workaround, not an official kunos fix.
- it cannot make a genuinely offline server reply.
- it writes the game's own config variables; it does not patch code.
- game updates can change the flag names or the packet; re-check the log.
- future anti-cheat or integrity systems may reject injected dlls. check before
  using it with future builds.

## diagnostics (maintainers)

`diag/diag_send.c` builds a small logging dll that hooks every outbound UDP path
(`sendto`, `send`, `WSASend`) and records length / destination / first bytes. it
is only needed when investigating what a new game build actually emits.
