#!/usr/bin/env python3
"""Stand-in for EA Sports Online (Tiger Woods PGA TOUR 2005, Xbox), for any
number of tw2005 runtimes at once.

Run it, then start each runtime with TW05_EA=1 (and TW05_EA_SERVER=<this
machine> when it is not 127.0.0.1) and a different RECOMP_P2P_NAME. The
runtime connects the title's TCP streams here; Xbox Live sign-in stays
answered in the runtime (src/runtime/xonline_signin.cpp).

Protocol (docs/phase5_ea_online.md): each message is a 4-byte command, a
4-byte status (big-endian, 0 = success; an error is four letters), a 4-byte
big-endian length of the whole message, then KEY=value lines and a NUL.
The title first asks the directory (port 20210) where the lobby is, then
signs in there (10901), and EA Messenger uses another stream (13505); all
three are served here by one handler.

    python scripts/ea_online_server.py [--host 0.0.0.0] [--ports 20210,10901,13505]
"""
import argparse
import asyncio
import itertools
import time

LOBBY_PORT = 10901
CATEGORIES = ("Stroke", "Match")
MODES = ("T", "I", "G", "E", "R", "C")   # the title's room mode letters
WHEN = "2004.9.20 12:0:0"


def msg(cmd, body=b"", status=0):
    if isinstance(body, str):
        body = body.encode("latin-1")
    if isinstance(status, str):
        status = int.from_bytes(status.encode("latin-1"), "big")
    payload = body + b"\0"
    return cmd.encode("latin-1") + status.to_bytes(4, "big") + (12 + len(payload)).to_bytes(4, "big") + payload


def kv(**fields):
    return "".join(f"{k}={v}\n" for k, v in fields.items())


def parse(body):
    out = {}
    for line in body.split("\n"):
        if "=" in line:
            k, v = line.split("=", 1)
            out[k] = v
    return out


class Room:
    def __init__(self, ident, name):
        self.ident, self.name, self.users = ident, name, []

    def record(self):
        return kv(I=self.ident, N=self.name, H="EA", D=self.name, A="10.0.0.1", T=len(self.users), L=50, P=0, C=0)


class Game:
    ids = itertools.count(1)

    def __init__(self, host, f, room):
        self.ident = next(Game.ids)
        self.name = f.get("NAME", "")
        self.params = f.get("PARAMS", "")
        self.maxsize = f.get("MAXSIZE", "2") or "2"
        self.minsize = f.get("MINSIZE", "2") or "2"
        self.custflags = f.get("CUSTFLAGS", "")
        self.sysflags = f.get("SYSFLAGS", "")
        self.room = room
        self.host = host
        self.players = [host]
        self.seed = int(time.time()) & 0xFFFFFF

    def record(self, me=None):
        f = dict(IDENT=self.ident, NAME=self.name, HOST=self.host.name, ROOM=self.room.ident if self.room else 0,
                 PARAMS=self.params, MAXSIZE=self.maxsize, MINSIZE=self.minsize, CUSTFLAGS=self.custflags,
                 SYSFLAGS=self.sysflags, PRIV=0, COUNT=len(self.players), NUMPART=len(self.players),
                 SEED=self.seed, WHEN=WHEN)
        if me is not None:
            f["SELF"] = me.name
        for i, p in enumerate(self.players):
            f[f"OPPO{i}"] = p.name
            f[f"OPID{i}"] = p.uid
            f[f"ADDR{i}"] = p.laddr   # the title's own (XNet) address, as it reported it
            f[f"LADDR{i}"] = p.laddr
            f[f"MADDR{i}"] = p.mac
            # Where that runtime really is (the title ignores it; the runtime
            # reads it to send its peer datagrams there across a LAN).
            f[f"RADDR{i}"] = p.addr
        return kv(**f)


class Server:
    def __init__(self):
        self.rooms = []
        for cat in CATEGORIES:
            for mode in MODES:
                self.rooms.append(Room(len(self.rooms) + 1, f"{cat}.{mode}.1"))
        self.clients = []
        self.games = {}
        self.uids = itertools.count(1)

    def room_named(self, name):
        return next((r for r in self.rooms if r.name == name), None)

    def in_room(self, room):
        return [c for c in self.clients if c.room is room and c.name]

    def push_room(self, room, cmd, body, skip=None):
        for c in self.in_room(room):
            if c is not skip:
                c.send(msg(cmd, body))


class Client:
    def __init__(self, server, reader, writer, port):
        self.s, self.r, self.w, self.port = server, reader, writer, port
        peer = writer.get_extra_info("peername")
        self.addr = peer[0] if peer else "0.0.0.0"
        self.laddr = self.addr
        self.mac = "$000000000000"
        self.name = ""
        self.uid = next(server.uids)
        self.room = None
        self.game = None

    def log(self, arrow, cmd, body):
        shown = body.replace("\n", "|")
        print(f"[{self.port} {self.name or self.addr}] {arrow} {cmd} {shown[:220]}", flush=True)

    def send(self, data):
        p = 0
        while p + 12 <= len(data):
            n = int.from_bytes(data[p + 8:p + 12], "big")
            status = data[p + 4:p + 8]
            body = data[p + 12:p + n].rstrip(b"\0").decode("latin-1")
            tag = data[p:p + 4].decode("latin-1") + ("" if status == b"\0\0\0\0" else f"/{status.decode('latin-1')}")
            self.log("->", tag, body)
            p += n
        self.w.write(data)

    def user_record(self):
        return kv(I=self.uid, N=self.name, T=0, S=0, G=self.game.ident if self.game else 0)

    async def run(self):
        self.s.clients.append(self)
        buf = b""
        try:
            while True:
                data = await self.r.read(4096)
                if not data:
                    break
                buf += data
                while len(buf) >= 12:
                    n = int.from_bytes(buf[8:12], "big")
                    if n < 12 or n > 0x10000:
                        buf = b""
                        break
                    if len(buf) < n:
                        break
                    cmd = buf[:4].decode("latin-1")
                    body = buf[12:n].rstrip(b"\0").decode("latin-1")
                    buf = buf[n:]
                    self.log("<-", cmd, body)
                    self.handle(cmd, body)
                await self.w.drain()
        except (ConnectionError, asyncio.IncompleteReadError):
            pass
        finally:
            self.leave_game()
            self.leave_room()
            self.s.clients.remove(self)
            self.w.close()
            print(f"[{self.port} {self.name or self.addr}] closed", flush=True)

    def leave_room(self):
        if self.room is not None:
            room, self.room = self.room, None
            if self in room.users:
                room.users.remove(self)

    def leave_game(self):
        g, self.game = self.game, None
        if g is None:
            return
        if self in g.players:
            g.players.remove(self)
        if g.host is self or not g.players:
            self.s.games.pop(g.name, None)
            for p in g.players:
                p.game = None
        elif g.room is not None:
            self.s.push_room(g.room, "+gam", g.record())

    def handle(self, cmd, body):
        f = parse(body)
        s = self.s
        if cmd == "@tic":
            return                                 # the cipher offer: no answer
        if cmd == "@dir":
            if "MAC" in f:
                self.mac = f["MAC"]
            self.send(msg("@dir", kv(ADDR="10.0.0.1", PORT=LOBBY_PORT, SESS=self.uid,
                                     MASK="0295f3f70ecb1757cd7001b9a7a5ac13")))
        elif cmd == "addr":
            self.laddr = f.get("ADDR", self.laddr)
            self.send(msg("addr"))
        elif cmd == "sele":
            out = msg("sele", body + "\n")
            for r in s.rooms:
                out += msg("+rom", r.record())
            self.send(out)
        elif cmd == "auth":
            self.name = f.get("GTAG") or f.get("NAME") or f"Player{self.uid}"
            self.mac = f.get("MAC", self.mac)
            self.send(msg("auth", kv(NAME=self.name, PERSONAS=self.name, LAST=WHEN, SINCE=WHEN, ADDR=self.addr,
                                     TOS=1, GTAG=self.name)))
        elif cmd == "pers":
            self.name = f.get("GTAG") or self.name
            self.send(msg("pers", kv(PERS=self.name, LAST=WHEN, PLAST=WHEN, LKEY="$0")))
        elif cmd == "cusr":
            self.send(msg("cusr", "", status="ndat"))   # EA Sports queries: no data
        elif cmd == "peek":
            r = s.room_named(f.get("NAME", ""))
            self.send(msg("peek", kv(NAME=f.get("NAME", ""), IDENT=r.ident if r else 0,
                                     COUNT=len(r.users) if r else 0)))
        elif cmd == "move":
            self.leave_room()
            r = s.room_named(f.get("NAME", ""))
            if r is None:
                self.send(msg("move"))
                return
            self.room = r
            r.users.append(self)
            out = msg("move", kv(NAME=r.name, IDENT=r.ident, COUNT=len(r.users)))
            for u in r.users:
                out += msg("+usr", u.user_record())
            for g in s.games.values():
                if g.room is r:
                    out += msg("+gam", g.record())
            self.send(out)
            s.push_room(r, "+usr", self.user_record(), skip=self)
        elif cmd == "gsea":
            games = [g for g in s.games.values() if self.room is None or g.room is self.room]
            out = msg("gsea", kv(COUNT=len(games)))
            for g in games:
                out += msg("+gam", g.record())
            self.send(out)
        elif cmd == "gcre":
            self.leave_game()
            g = Game(self, f, self.room)
            s.games[g.name] = g
            self.game = g
            self.send(msg("gcre", g.record(self)))
            if g.room is not None:
                s.push_room(g.room, "+gam", g.record())
            else:
                self.send(msg("+gam", g.record()))
        elif cmd == "gjoi":
            g = s.games.get(f.get("NAME", "")) or next(
                (x for x in s.games.values() if str(x.ident) == f.get("IDENT", "")), None)
            if g is None:
                self.send(msg("gjoi", "", status="nfnd"))
                return
            self.leave_game()
            g.players.append(self)
            self.game = g
            # Everyone in the game gets its updated record as +mgm ("my game",
            # which the lobby library hands to the title with +ses and +msg).
            # +agm, sent to the host here at first, made it leave and delete
            # the game at once.
            self.send(msg("gjoi", g.record(self)))
            for p in g.players:
                p.send(msg("+mgm", g.record(p)))
            # A full game starts its session: +ses (the record with every
            # player's addresses) to each, after which the titles connect to
            # each other directly. The joiner waited for it and gave up
            # ("connection failed").
            try:
                full = len(g.players) >= int(g.maxsize)
            except ValueError:
                full = len(g.players) >= 2
            if full:
                for p in g.players:
                    p.send(msg("+ses", g.record(p)))
            if g.room is not None:
                s.push_room(g.room, "+gam", g.record())
        elif cmd == "mesg":
            # A private message (PRIV=<persona>): the title's own join
            # handshake rides on these -- "blockbcheck" / "blockbno", then
            # "appreq" / "appyes" -- before the joiner sends gjoi. Delivered
            # as +msg: F holds flag letters (P = private, bit 16, plus the
            # sender's ATTR letters), N the sender, T the text.
            to = f.get("PRIV", "")
            target = next((c for c in s.clients if c.name == to and c.port == LOBBY_PORT), None)
            if to and target is None:
                self.send(msg("mesg", "", status="nusr"))
                return
            out = kv(N=self.name, T=f.get("TEXT", ""), F="P" + f.get("ATTR", ""), TEXT=f.get("TEXT", ""),
                     ATTR=f.get("ATTR", ""), PRIV=to)
            if target is not None:
                target.send(msg("+msg", out))
            elif self.room is not None:                   # room chat
                s.push_room(self.room, "+msg", kv(N=self.name, T=f.get("TEXT", ""), F="C"), skip=None)
            self.send(msg("mesg"))
        elif cmd == "user":
            # A persona looked up (PERS=): its user record.
            who = next((c for c in s.clients if c.name == f.get("PERS", "") and c.port == LOBBY_PORT), None)
            self.send(msg("user", who.user_record() + kv(PERS=who.name) if who else ""))
        elif cmd in ("glea", "gdel"):
            self.leave_game()
            self.send(msg(cmd))
        else:
            self.send(msg(cmd))                    # not modelled: success, no fields


async def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--ports", default="20210,10901,13505")
    a = ap.parse_args()
    srv = Server()
    servers = []
    for port in (int(p) for p in a.ports.split(",")):
        async def on_client(reader, writer, port=port):
            await Client(srv, reader, writer, port).run()
        servers.append(await asyncio.start_server(on_client, a.host, port))
        print(f"listening on {a.host}:{port}", flush=True)
    await asyncio.gather(*(x.serve_forever() for x in servers))


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
