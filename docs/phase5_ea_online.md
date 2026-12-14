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

## Next

- In EA's lobby protocol the `@dir` reply carries the lobby server's
  `ADDR`, `PORT`, `SESS` and `MASK`; the title reconnects there and goes on
  to `addr`, `skey`, `auth` and the rest. A stand-in answers `@dir` by
  pointing back at itself, then each later message in turn, captured the
  same way.
- The `@tic` offer suggests the stream may be RC4-encrypted after the key
  exchange; the first replies decide whether it is.
- The virtual sockets need a host TCP connection to reach a stand-in; host
  sockets belong in the xboxrecomp platform layer (`src/runtime` stays SDL3
  and C++20 only).
