# Phase 5: EA Sports Online (TCP 20210)

After Xbox Live sign-in (`src/runtime/xonline_signin.cpp`), the title opens a
TCP stream to its EA Sports Online service and speaks EA's lobby protocol.
EA's servers are gone; this records what the title sends so a stand-in
(`scripts/ea_online_server.py`) can answer it.

## Capture

`TW05_EA_CAPTURE=1` makes stream sockets virtual: connect succeeds at once,
select reports writable, every byte sent is logged (`[EA]` in stderr) and
appended to `build/ea_capture.bin` (`TW05_EA_CAPTURE_FILE`). Nothing is ever
received, so the title gives up after its first exchange and retries.

Connection: `socket(AF_INET, SOCK_STREAM, 0)`, `ioctlsocket(FIONBIO)`,
`connect` to the address `XOnlineGetServiceInfo(0x45410004)` returned
(10.0.0.1 here), port 20210, then `select` for writable, `getpeername`.

## Framing

Each message: 4-byte command (ASCII), 4 bytes of flags / sub-command (zero
here), 4-byte big-endian length of the whole message including this 12-byte
header, then the body: `KEY=value` lines separated by `\n`, ending in `\0`.

## First exchange (title -> server)

1. `@tic`, 23 bytes: body `RC4+MD5-V2\0`, the stream cipher the title offers.

       40 74 69 63 00 00 00 00 00 00 00 17 52 43 34 2B  @tic........RC4+
       4D 44 35 2D 56 32 00                             MD5-V2.

2. `@dir`, 89 bytes: the directory request.

       MAC=$0050f2000001     (the XNet address the shim hands out)
       SKU=14798
       SLUS=SLUS_21002
       VERS=XBX/Final1
       FROM=us
       LANG=en

The title then `recv`s 12 bytes (a reply header) and, with none, closes the
socket and retries ("Signing in to EA Sports Online...").

## Built-in stand-in (`TW05_EA=1`)

The virtual sockets answer the protocol in-process
(`src/runtime/xonline_signin.cpp`, `ea_handle`). With it Play Online reaches
the **Online Main Menu**. The full sign-in, title -> stand-in:

| Socket | Message | Title sends | Stand-in answers |
|---|---|---|---|
| 20210 | `@tic` | `RC4+MD5-V2` | nothing |
| 20210 | `@dir` | MAC, SKU, VERS, FROM, LANG | `ADDR=10.0.0.1 PORT=10901 SESS=1 MASK=...` |
| 10901 | `addr` | `ADDR=10.0.0.1 PORT=20000` | empty success |
| | `skey` | `SKEY=$5075626c6963204b6579` ("Public Key") | empty success |
| | `news` | `NAME=7 LANG=en` | empty success |
| | `sele` | `ROOMS=1 GAMES=1 USERS=1 MESGS=1 MYGAME=1` | empty success |
| | `auth` | MAC, SKU, VERS, `GTAG`, `XUID`, `MID`, `PASS=$`, `MASK=1` | `NAME PERSONAS LAST SINCE ADDR TOS GTAG` |
| | `pers` | `GTAG XUID MID MAC` | `PERS LAST PLAST LKEY` |
| | `cusr` | `CMD=myrnk`, `CMD=tfrst` (EA Sports queries) | status `ndat` (no data) |
| | `chal` | `PERS=*` | empty success |
| | `AUTH` | `PROD="Tiger 2005" VERS=1.0 USER=/XBL/TIGER-CONSOLE-2005/ntsc` (EA Messenger) | empty success |
| | `EPGT` | `LRSC=XBL ID=4` | empty success |
| | `RGET` | `LIST=B` / `LIST=I` (buddy / ignore lists) | empty success |
| | `PSET` | presence: `SHOW=CHAT STAT=... SESS=...` | empty success |

Replies use the request's command, status 0 and a `KEY=value` body. What
the handlers need, learned from crashes:

- `pers`: `_PersCallback` parses `LAST` / `PLAST` as `%u.%u.%u %u:%u:%u` and
  converts the date; missing, it used uninitialised values. `STAT` (stats,
  `!`-terminated) and `EX-GAME` are optional (warnings only).
- `cusr`: the body is the query's own data, not `KEY=value` lines (`tfrst`'s
  `_RankListRangesCallback` sscanfs six integers). A non-zero status takes
  each handler's no-data path.
- `@tic`: no reply; the stream stayed plain text through the whole sign-in,
  so the RC4 offer is not taken up without one.

## Rooms and games

Rooms are pushed after `sele` as `+rom` records (fields `I` id, `N` name,
`H` host, `D` description, `A`, `T` users, `L` limit, `P`, `C`). The title
finds rooms by name prefix: `Online_GetRoomAtIndex` (0xA7C30) sprintfs
`"%s.%s."` from its category table (0xE9710: game types 0 and 27 `Stroke`,
1 and 25 `Match`) and its mode letters (0xE97A0: `T I G E R C`). The lobby
screen groups rooms as EAST, WEST, CREATED, BEGINNER, ADVANCED; entering
`Match.T.1` showed as EAST. The stand-in serves `Stroke|Match` x
`T|I|G|E|R|C`, ids 1-12, all named `<cat>.<mode>.1`.

Entering a room and creating a game (OptiMatch), title -> stand-in:

| Message | Title sends | Stand-in answers |
|---|---|---|
| `peek` | `NAME=Match.T.1` | `NAME IDENT COUNT` |
| `move` | `NAME=Match.T.1 IDENT=7` (empty to leave) | `NAME IDENT COUNT`, then `+usr` for the title's user (`I N T S G`) |
| `auxi` | `TEXT=H%3d0%0aL%3d1%0a` | empty success |
| `gsea` | `START=0 COUNT=50 ASYNC=1 SYSFLAGS=0 SYSMASK=524288` | `COUNT=0` |
| `gcre` | `NAME="Player's Stroke Play" PARAMS=CR%3d0%0aG%3d0%0aS%3d30...` | game record, also pushed as `+gam` |
| `glea` / `gdel` | `NAME=... FORCE=1` | empty success |

The game record's fields (the EA lobby library's names, 0x2711F0, 0x271900,
0x294BC0): `IDENT NAME HOST ROOM PARAMS MAXSIZE MINSIZE COUNT CUSTFLAGS
SYSFLAGS PRIV WHEN SEED NUMPART SELF` and per player `OPPO%d OPID%d ADDR%d
LADDR%d MADDR%d`. With an empty `gcre` reply the title left and deleted its
game at once; with the record it stays in its pre-game room ("ONLINE
PLAY": the host's stats, the player list, the game).

## Two players: `scripts/ea_online_server.py`

The same lobby, multi-client, as a standalone server (ports 20210, 10901,
13505). With `TW05_EA=1` the runtime connects the title's TCP streams to
`TW05_EA_SERVER` (default 127.0.0.1) over SDL3_net, on the port the title
asked for; if the directory port does not answer, the built-in stand-in
takes over. Each runtime gets its own XNet address and MAC (10.0.0.x and
00:50:F2:00:00:x from its gamertag, `TW05_P2P_ADDR` to pick): a joiner whose
record carried the host's own MAC was dropped.

    python scripts/ea_online_server.py
    $env:TW05_EA=1; $env:RECOMP_P2P_NAME="Player1"; build\win\Release\tw2005.exe
    $env:TW05_EA=1; $env:RECOMP_P2P_NAME="Player2"; build\win\Release\tw2005.exe

Joining (OptiMatch, same room), host Player1 / joiner Player2:

| Step | Sent | Server |
|---|---|---|
| 1 | P2 `user PERS=Player1` | P1's user record |
| 2 | P2 `mesg TEXT=blockbcheck=1 PRIV=Player1 ATTR=N3` | delivered to P1 as `+msg N=Player2 T=... F=PN3` |
| 3 | P1 `mesg TEXT=blockbno=1 PRIV=Player2` | delivered to P2 |
| 4 | P2 `gjoi NAME=...` | `gjoi` record to P2; `+mgm` (updated record) to both |
| 5 | (game full) | `+ses` (the record, both players' addresses) to both |

The title's join handshake rides on private chat (`+msg`; `F` is a string
of flag letters, one bit each from a table at 0x2949D0: `P` = private, bit
16). Its vocabulary (strings at 0x2733xx / 0x2745xx): `blockbcheck`,
`blockbno` / `blockbyes`, `appreq`, `appyes` / `appno`, `appcancel`,
`accept`, `decline`, `revoke`, `busy`, `abort`, `badmatch`, `joinme`.
Approval (`appreq`) was not asked for an open game.

What the server must not send: `+agm` to the host made it leave and delete
the game; with `+mgm` it stays. Without `+ses` the joiner waited and failed.

After `+ses` both show "Joining game (host)" / "(client)", then "Unable To
Connect To Peer" unless the titles reach each other directly.

### The peer link

- XONLINE 0x232B36 looks a session up by the id from the lobby record (the
  MAC: `F200004D`, `50` for 10.0.0.77). Its last argument is the result
  block: XNADDR at +0x18, key id at +0x3C, key at +0x44. Answered with the
  peer's address and the shared logon key.
- XNetXnAddrToInAddr (0x2533BB) turns that XNADDR into the address to send
  to. With the block left empty the lifted one gave 127.0.0.1, and both
  titles sent their 10-byte hello to themselves.
- Each title binds a VDP socket (`socket(2, 2, 254)`) to port 1000 and
  exchanges datagrams with sendto / recvfrom. These are virtual: every
  runtime has one real UDP socket on 40000 + its address's last octet, and
  an 8-byte header carries the sender and the two guest ports.
- A peer's real address comes from `RADDR<n>` (added to the record by the
  server) or its first datagram. One the server sees as 127.0.0.1 is at
  `TW05_EA_SERVER`'s address. On a LAN, UDP 40002-40251 must be open.

### Where it stops (parked)

Two instances connect: both log "Connection established" and "Link running",
and the VoIP link finds its peer on port 6000. Over the link each side sends
two blocks, tagged `1rts` with their size: 0x1734 bytes (it carries golfer
part names, so probably the player's golfer) and 0x1008 bytes. After that
neither sends more, both stay on "Joining game (host)" / "(client)", and
neither logs an error. What they wait for is not known.

To pick it up:

- `TW05_TITLE_LOG=1` prints the title's own debug messages (`[TITLE]`; its
  printf at 0xEB560 is compiled out to a `ret` but still called).
- `TW05_LIVE_TRACE=1` logs the calls and the first 400 peer datagrams.
- The title's side is `Online\NetGame.c`: 0xB65D0 (the per-frame update),
  0xB6680 (the session lookup), 0xB6910 (the connect); "Connection
  established" is logged at 0xB6899. Next: who consumes the 0x1008 block.

## Next

- Find what both titles wait for after the two blocks (above), then the
  first tee.
- Quick Play still sends nothing; it may want rooms of one category or a
  populated game list.
- The `@tic` offer suggests the stream may be RC4-encrypted after the key
  exchange; the first replies decide whether it is.
- The virtual sockets need a host TCP connection to reach a stand-in; host
  sockets belong in the xboxrecomp platform layer (`src/runtime` stays SDL3
  and C++20 only).
