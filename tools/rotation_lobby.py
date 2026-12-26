"""Loopback stand-in for private rotation rooms. No accounts or game processes.

Each TCP stream starts with a versioned hello and a Create/Join frame. See
mu_wire.toml MU_CMD_ROTATION for subsequent network-order requests and replies.
Only the two assigned UDP ports enter the normal local Direct ticket.
"""
import argparse
import asyncio
from dataclasses import dataclass
import secrets
from time import monotonic
from struct import Struct

HELLO = Struct("!4s8sH10s")
REQUEST = Struct("!BBHIBBHH")
STATE = Struct("!HII12BHHBB")
MEMBER = Struct("!10sHBHH")
NOTICE = Struct("!32s")
SIZE = STATE.size + MEMBER.size * 8 + NOTICE.size
(POLL, CREATE, JOIN, LEAVE, READY, WATCH, LINE, RULE, LENGTH,
 PICK, SCORE, RESULT, CANCEL, RENEW, START) = range(15)
IDLE, SELECT, PLAY, FINISH = range(4)
QUIT_0, QUIT_1, TIE = 2, 3, 255


def advance(order, history, winner, end, loser_stays, best_of, forfeit=False):
    """Seats 0 and 1 play. The FIFO line ends just before the stands at end."""
    if winner not in (0, 1):
        raise ValueError("no agreed singles winner")
    history += str(winner)
    if history.count(str(winner)) > best_of // 2:
        history = ""
    if end > 2 and (not history or forfeit):
        keep = winner if forfeit else winner ^ loser_stays
        order = (order[keep], *order[2:end], order[1-keep], *order[end:])
    return order, history


@dataclass(eq=False)
class Player:
    port: int
    name: bytes
    writer: asyncio.StreamWriter
    fighter: int = 255
    wins: int = 0
    streak: int = 0


class Room:
    def __init__(self, code, version):
        self.code, self.version = code, version
        self.order, self.end, self.owner = (), 0, None
        self.revision = self.round = 0
        self.loser, self.length, self.history, self.last = False, 1, "", None
        self.notice, self.retry = b"", False
        self.timer = None
        self.reset()

    def reset(self):
        if self.timer:
            self.timer.cancel()
            self.timer = None
        self.round += 1
        self.ready, self.started, self.results = set(), set(), {}
        self.deadline = None
        self.phase, self.score = IDLE, (0, 0, 0, 0)

    def join(self, p):
        if len(self.order) >= 8 or any(m.port == p.port for m in self.order):
            return False
        self.owner = self.owner or p
        self.order = (*self.order[:self.end], p, *self.order[self.end:])
        self.end += 1
        return True

    def remove(self, p, watch=False, dropped=False):
        pos = self.order.index(p)
        if pos < self.end:
            if pos < 2:
                if self.phase in (PLAY, FINISH):
                    if dropped:
                        self.last, self.notice = None, b"No contest: disconnected"
                        self.reset()
                    else:
                        self.finish(QUIT_0 + pos)
                else:
                    self.reset()
                self.history, self.retry = "", False
            self.end -= 1
        self.order = tuple(m for m in self.order if m != p)
        if watch:
            self.order += (p,)
        elif p == self.owner:
            self.owner = self.order[0] if self.order else None

    def finish(self, result):
        self.last = None
        retry, self.retry = self.retry, False
        if result == TIE:
            self.notice = b"Tie: replay"
        elif result in (0, 1, QUIT_0, QUIT_1):
            forfeit = result in (QUIT_0, QUIT_1)
            winner = 1 - (result - QUIT_0) if forfeit else result
            won, lost = self.order[winner], self.order[1-winner]
            self.last = won
            self.notice = lost.name + b" left: " + won.name + b" wins" if forfeit else b""
            self.order, self.history = advance(self.order, self.history, winner, self.end,
                                               self.loser, self.length, forfeit)
            if not self.history:
                won.wins = min(65535, won.wins + 1)
                won.streak = min(65535, won.streak + 1)
                lost.streak = 0
            elif forfeit and self.end > 2:
                # A replacement never inherits the quitter's unfinished set.
                self.history = ""
        elif retry and self.end > 2:
            self.notice = b"No contest: pair to back"
            self.order = (*self.order[2:self.end], *self.order[:2], *self.order[self.end:])
            self.history = ""
        else:
            self.notice, self.retry = b"No contest: replay", True
        self.reset()

    def act(self, p, op, value, number, score=(0, 0, 0, 0)):
        if self.deadline is not None and monotonic() >= self.deadline:
            self.expire(self.round)
        if number != self.round:
            return False
        pos = self.order.index(p)
        playing = pos < min(2, self.end)
        if op == WATCH and pos < self.end and not (playing and self.phase):
            self.remove(p, True)
        elif op == LINE and pos >= self.end:
            self.order = (*self.order[:self.end], p, *self.order[self.end:pos], *self.order[pos+1:])
            self.end += 1
        elif op in (RULE, LENGTH) and p == self.owner and not self.phase and not self.history:
            if op == RULE and value in (0, 1):
                self.loser = bool(value)
            elif op == LENGTH and value in (1, 3, 5):
                self.length = value
            else:
                return False
            self.reset()
        elif not playing or self.end < 2:
            return False
        elif op == READY and not self.phase and p not in self.ready:
            self.ready.add(p)
            if len(self.ready) == 2:
                self.phase = SELECT
        elif op == CANCEL and self.phase in (SELECT, PLAY):
            self.reset()
        elif op == PICK and self.phase == SELECT:
            p.fighter = value
        elif op == START and self.phase == SELECT and p not in self.started:
            self.started.add(p)
            if pos == 0:
                self.score = score
            if len(self.started) == 2:
                self.phase, self.deadline = PLAY, monotonic() + 1200
        elif op == SCORE and pos == 0 and self.phase == PLAY and self.score != score:
            self.score = score
        elif op == RESULT and self.phase in (PLAY, FINISH) and p not in self.results:
            self.results[p] = value
            self.phase = FINISH
            self.deadline = min(self.deadline, monotonic() + 12)
            if len(self.results) == 2:
                self.finish(value if len(set(self.results.values())) == 1 else None)
        else:
            return False
        return True

    def broadcast(self, scores_only=False):
        self.revision += 1
        rows = b"".join(MEMBER.pack(m.name, m.port, m.fighter, m.wins, m.streak)
                        for m in self.order).ljust(MEMBER.size * 8, b"\0")
        ready = sum(1 << i for i, m in enumerate(self.order) if m in self.ready)
        last = self.order.index(self.last) + 1 if self.last in self.order else 0
        for i, m in enumerate(self.order):
            if scores_only and i < 2:
                continue  # Only waiting players display live scores.
            state = STATE.pack(self.code, self.revision, self.round, self.phase, len(self.order),
                               self.end, i, self.order.index(self.owner), self.loser, self.length,
                               self.history.count("0"), self.history.count("1"), ready, *self.score, last, 0)
            if m.writer.transport.get_write_buffer_size() > 65536:
                m.writer.close()
            elif not m.writer.is_closing():
                m.writer.write(state + rows + NOTICE.pack(self.notice))

    def expire(self, number):
        if self.round == number and self.phase in (PLAY, FINISH):
            self.finish(None)
            self.broadcast()


class Service:
    def __init__(self):
        self.rooms = {}

    async def client(self, reader, writer):
        room = None
        dropped = True
        try:
            data = await asyncio.wait_for(reader.readexactly(HELLO.size + REQUEST.size), 5)
            magic, version, port, name = HELLO.unpack_from(data)
            op, _, code, *_ = REQUEST.unpack_from(data, HELLO.size)
            name = name.rstrip(b"\0")
            if magic != b"ROT2" or not port or not name.isalnum() or len(name) > 9 or op not in (CREATE, JOIN):
                return
            if op == CREATE:
                if len(self.rooms) >= 9000:
                    return
                code = 1000 + secrets.randbelow(9000)
                while code in self.rooms:
                    code = 1000 + (code - 999) % 9000
                self.rooms[code] = Room(code, version)
            candidate = self.rooms.get(code)
            p = Player(port, name, writer)
            if not candidate or candidate.version != version or not candidate.join(p):
                return
            room = candidate
            room.broadcast()
            while True:
                op, value, _, number, *score = REQUEST.unpack(await reader.readexactly(REQUEST.size))
                if op == LEAVE:
                    dropped = False
                    break
                if room.act(p, op, value, number, tuple(score)):
                    if (op == START and room.phase == PLAY) or (op == RESULT and room.phase == FINISH):
                        if room.timer:
                            room.timer.cancel()
                        room.timer = asyncio.get_running_loop().call_later(room.deadline - monotonic(), room.expire, number)
                    room.broadcast(scores_only=op == SCORE)
                    await writer.drain()
        except (asyncio.IncompleteReadError, ConnectionError, asyncio.TimeoutError):
            pass
        finally:
            if room:
                room.remove(p, dropped=dropped)
                if room.order:
                    room.broadcast()
                else:
                    del self.rooms[room.code]
            writer.close()


async def serve(port):
    server = await asyncio.start_server(Service().client, "127.0.0.1", port)
    async with server:
        print(f"Rotation listening on 127.0.0.1:{port}", flush=True)
        await server.serve_forever()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=int)
    asyncio.run(serve(parser.parse_args().port))
