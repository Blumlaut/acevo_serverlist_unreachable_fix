basically what ac evo does when you refresh the server list is roughly this:

- it downloads the server list normally
- it creates one temporary udp socket
- it sends a tiny 10-byte udp ping packet to every listed server endpoint
- the packet starts with `05 00` and contains a shared random token
- servers that receive it should immediately return `06 00` with the same token
- ac evo uses those replies to calculate ping and decide whether a server is responsive

in my capture, ac evo sent around 860 udp packets to 220 ip addresses in less than 25ms, using only one udp socket. in other words, that is around 36k packets per second.

after about 1.3 seconds evo considers the first unanswered requests failed, then it marks the remaining servers unresponsive after about 5 seconds.

i captured the traffic on both my server and my client and confirmed that the ping evo sent did not make it to the server before evo gave up. the same server responded normally to an identical udp query sent outside of the full server-list burst.

so the issue seems to be the server browser's unpaced udp fan-out. depending on the router, isp, carrier nat, routing path, or udp flood/rate-limit behavior, some of those packets can be dropped before reaching the server.

this is a small experimental workaround for that behavior.

## what this does

this tool injects a dll into the running `assettocorsaevo.exe` process. it hooks `ws2_32!sendto` and only handles the ac evo server-browser query packet:

- outbound udp only
- exactly 10 bytes long
- starts with `05 00`

matching packets are copied into a queue and sent in batches of 25 every 10ms. an 860 packet browser refresh takes roughly 350ms instead of about 25ms, which still fits inside evo's initial timeout window.

it leaves normal udp traffic, tcp, steam traffic, https traffic, incoming packets, game files, server files, firewall rules, and router settings alone.

close the game completely to remove the shim.

## compile

### requirements

- windows x64
- visual studio 2022 build tools or visual studio community
- the `desktop development with c++` workload

### build steps

1. extract this folder somewhere writable.
2. double-click `build.bat`.
3. wait for `build succeeded`.

it creates these files:

```text
udp_pacer.dll
injector.exe
```

the archive also includes prebuilt x64 versions of both files for people who only want to test it.

## how to use it

1. start ac evo normally and wait until you reach the main menu.
2. double-click `inject.bat`.
3. open the multiplayer server browser.
4. click refresh.
5. close and restart ac evo whenever you want to disable the shim.

run `inject.bat` at the same privilege level as the game. if the game was started as administrator, run `inject.bat` as administrator too.

inject the dll once per game launch. restart the game before trying again if you are unsure whether it is already injected.

## checking that it worked

the dll writes a small log here:

```text
%temp%\acevo-udp-pacer.log
```

a successful injection writes:

```text
iat hook installed for ws2_32!sendto
```

the first server-list refresh writes:

```text
worker started; pacing 25 query datagrams / 10 ms
```

## notes

- this is an experimental workaround, not an official kunos fix.
- it cannot make a genuinely offline server reply.
- game updates can change the executable and require a rebuild or source update.
- future anti-cheat or integrity systems may reject injected dlls. check before using it with future builds.