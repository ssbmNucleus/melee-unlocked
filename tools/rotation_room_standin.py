"""Private Rotation rooms for offline clients. Run with --port 8791 (loopback only).
Synthetic identities only. No disk, account lookup or outbound network. Pass
clock= to make_server for deterministic seconds, or use --no-rate-limits for
accelerated game scripts. See rotation-room-contract.json for the protocol.
"""
import argparse
import json
import math
import re
import secrets
import threading
import time
import uuid
from http.server import ThreadingHTTPServer
from urllib.parse import urlsplit

import lobby_standin as http

ALPHABET = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'
INVITE = re.compile(r'[0-9A-HJKMNP-TV-Z]{5}-[0-9A-HJKMNP-TV-Z]{5}')
VERSION = re.compile(r'[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}(-[0-9a-z.]{1,16})?')
CODE = re.compile(r'[A-Z0-9ぁ-んァ-ヶー]{1,7}#[0-9]{1,7}')
ENTRY = ('request_id', 'name', 'build', 'version', 'connect_code')
COMMAND = ('seq', 'round', 'pair')
EXTRA = {'ready': (), 'cancel': (), 'sit_out': (), 'rejoin': (), 'renew': (), 'start': (),
         'edit': ('stays', 'best_of'), 'pick': ('pick',), 'result': ('outcome', 'member_id')}
FIELDS = {'create': ENTRY, 'join': (*ENTRY, 'invite'), 'resume': (), 'poll': ('revision',),
          'seat': ('seq',), 'action': (*COMMAND, 'op'), 'handoff': COMMAND}


def require(ok, code='conflict', status=409):
    if not ok:
        raise http.LobbyError(status, code, code)


def matches(pattern, value):
    return isinstance(value, str) and pattern.fullmatch(value)


def integer(value, minimum=1, maximum=2147483647):
    return http._is_integer(value) and minimum <= value <= maximum


def validate(kind, req):
    fields = FIELDS[kind]
    allowed = (*fields, 'stays', 'best_of', 'pick', 'outcome', 'member_id') if kind == 'action' else fields
    b = http.read_json_body(req, allowed, required=True)
    if kind == 'join' and isinstance(b.get('invite'), str) and b['invite'].isascii():
        b['invite'] = b['invite'].upper().translate(str.maketrans('OIL', '011'))
    op = b.get('op')
    if kind == 'action':
        require(isinstance(op, str) and op in EXTRA, 'invalid_body', 400)
        fields += EXTRA[op]
    require(not b.keys() - set(fields), 'unknown_field', 400)
    require(len(b) == len(fields), 'invalid_body', 400)
    valid = True
    if kind in ('create', 'join'):
        name, code = b['name'], b['connect_code']
        valid = (matches(http.UUID_RE, b['request_id']) and matches(http.NAME_RE, name)
                 and len(name) <= 10 and '  ' not in name and matches(http.BUILD_RE, b['build'])
                 and matches(VERSION, b['version']) and matches(CODE, code) and len(code.encode('shift_jis')) <= 18
                 and (kind == 'create' or matches(INVITE, b['invite'])))
    elif kind == 'poll':
        valid = integer(b['revision'], 0)
    elif kind != 'resume':
        valid = integer(b['seq'])
        if kind != 'seat':
            pair = b['pair']
            valid = (valid and integer(b['round']) and isinstance(pair, list) and len(pair) <= 2
                     and all(matches(http.UUID_RE, x) for x in pair) and len(set(pair)) == len(pair))
        if op == 'edit':
            valid = (valid and b['stays'] in ('winner', 'loser') and integer(b['best_of'])
                     and b['best_of'] in (1, 3, 5))
        elif op == 'pick':
            valid = valid and integer(b['pick'], 0, 254)
        elif op == 'result':
            valid = valid and b['outcome'] in ('win', 'quit', 'tie', 'desync') and (
                matches(http.UUID_RE, b['member_id']) if b['outcome'] in ('win', 'quit') else b['member_id'] is None)
    require(valid, 'invalid_body', 400)
    return {k: int(v) if isinstance(v, float) else v for k, v in b.items()}


def advance(line, score, winner, loser_stays, best_of, quit_game=False):
    """Return line, score and whether the game decided the set."""
    if winner not in (0, 1):
        raise ValueError('no agreed singles winner')
    score = list(score)
    score[winner] += 1
    won = score[winner] > best_of // 2
    if len(line) > 2 and (won or quit_game):
        keep = winner if quit_game else winner ^ loser_stays
        line = [line[keep], *line[2:], line[1 - keep]]
        score = [0, 0]
    return line, [0, 0] if won else score, won


class Seat:
    def __init__(self, b, now):
        self.name, self.code = b['name'], b['connect_code']
        self.seen = now
        self.seq = self.wins = self.streak = 0
        self.token_hash = self.previous_hash = self.proof = self.pick = None
        self.hits = {}

    def rotate(self, previous=None):
        self.previous_hash = previous
        token = http.new_token()
        self.token_hash = http.hash_token(token)
        return token


class Room:
    def __init__(self, b, invite, now):
        self.id = str(uuid.uuid4())
        self.build, self.version = b['build'], b['version']
        self.invite_hash, self.invite_until = http.hash_token(invite), now + 1800
        self.closes = now + 10800
        self.seats, self.requests = {}, {}
        self.line, self.stands, self.recent = [], [], []
        self.host, self.stays, self.best_of = None, 'winner', 1
        self.revision, self.round = 0, 0
        self.reset(now, True)

    @property
    def pair(self):
        return self.line[:2]

    def reset(self, now, new_pair=False):
        self.round += 1
        self.phase, self.deadline = 'idle', now + 90 if len(self.line) >= 2 else None
        self.ready, self.started, self.claimed = [], [], set()
        self.report = self.play_until = None
        for seat in self.seats.values():
            seat.pick = seat.proof = None
        if new_pair:
            self.score, self.dispute, self.stall = [0, 0], False, False

    def reset_idle(self, now):
        deadline = self.deadline
        self.reset(now)
        self.deadline = deadline

    def join(self, b, now, entry_hash, mid):
        self.requests[b['request_id']] = mid
        seat = self.seats[mid] = Seat(b, now)
        seat.entry_hash = entry_hash
        names = {s.name.lower() for x, s in self.seats.items() if x != mid}
        suffix = 1
        while seat.name.lower() in names:
            suffix += 1
            seat.name = f"{b['name'][:8].rstrip()}.{suffix}"
        self.host = self.host or mid
        self.line.append(mid)
        if self.revision and len(self.line) <= 2:
            self.reset(now, True)
        self.revision += 1

    def authenticate(self, digest):
        # Recheck under the store lock after this optimistic lookup.
        for mid, seat in self.seats.copy().items():
            if any(secrets.compare_digest(digest, h or '') for h in (seat.token_hash, seat.previous_hash)):
                return mid

    def remove(self, ids, now, sit=False):
        old = self.pair
        self.line = [x for x in self.line if x not in ids]
        if sit:
            self.stands.extend(ids)
        else:
            self.stands = [x for x in self.stands if x not in ids]
            for x in ids:
                del self.seats[x]
            if self.host in ids:
                self.host = next(iter(self.line + self.stands), None)
        if old != self.pair:
            self.reset(now, True)
        self.revision += 1

    def abandon(self, now):
        rotate = self.stall and len(self.line) > 2
        if rotate:
            self.line = self.line[2:] + self.pair
        self.stall = not rotate
        self.reset(now, rotate)

    def finish(self, now, outcome='no_contest', target=None):
        pair, winner, won, rotation = self.pair, None, False, 'none'
        self.stall = False
        if outcome in ('win', 'quit'):
            idx = pair.index(target) ^ (outcome == 'quit')
            winner = pair[idx]
            self.line, self.score, won = advance(self.line, self.score, idx, self.stays == 'loser',
                                                  self.best_of, outcome == 'quit')
            if won:
                self.seats[winner].wins += 1
                self.seats[winner].streak += 1
                self.seats[pair[1 - idx]].streak = 0
            if self.pair != pair:
                rotation = 'one'
        elif outcome == 'no_contest' and self.dispute and len(self.line) > 2:
            self.line = self.line[2:] + pair
            rotation = 'both'
        self.dispute = outcome == 'no_contest'
        self.recent = [dict(round=self.round, pair=pair, outcome=outcome, winner=winner,
                            set_won=won, rotation=rotation), *self.recent[:4]]
        self.reset(now, pair != self.pair)

    def live(self, now):
        return self.seats and (now < self.closes or self.phase in ('playing', 'settling'))

    def expire(self, now):
        gone = [x for x, s in self.seats.items() if s.seen + 90 <= now]
        if gone:
            self.remove(gone, now)
        if self.deadline is not None and now >= self.deadline:
            if self.phase == 'idle':
                self.remove([x for x in self.pair if x not in self.ready], now, True)
            else:
                if self.phase == 'setup':
                    self.abandon(now)
                else:
                    play_until = self.play_until or self.deadline
                    self.finish(now)
                    self.deadline = max(self.deadline, play_until)
                self.revision += 1

    def command(self, mid, b, now, invite):
        op, seat = b.get('op', 'handoff'), self.seats[mid]
        fighter = mid in self.pair
        if op in ('edit', 'renew'):
            require(mid == self.host, 'forbidden', 403)
            require(now < self.closes)
        elif op not in ('sit_out', 'rejoin'):
            require(fighter and len(self.pair) == 2, 'forbidden', 403)
        if op == 'handoff':
            require(self.phase == 'setup' and len(self.ready) == 2)
            self.claimed.add(mid)
            other = self.pair[1 - self.pair.index(mid)]
            return dict(round=self.round, opponent_id=other, connect_code=self.seats[other].code,
                        proof=seat.proof, opponent_fingerprint=http.hash_token(self.seats[other].proof))
        if op == 'sit_out':
            require(mid in self.line and (not fighter or self.phase == 'idle'))
            self.remove([mid], now, True)
            return
        if op == 'rejoin':
            require(mid in self.stands)
            self.stands.remove(mid)
            self.line.append(mid)
            if len(self.line) <= 2:
                self.reset(now, True)
        elif op == 'edit':
            require(self.phase == 'idle' and self.score == [0, 0])
            self.stays, self.best_of = b['stays'], b['best_of']
            self.reset_idle(now)
        elif op == 'renew':
            self.invite_hash, self.invite_until = http.hash_token(invite), now + 1800
        elif op == 'ready':
            require(self.phase == 'idle' and mid not in self.ready)
            self.ready.append(mid)
            if len(self.ready) == 2:
                self.phase, self.deadline = 'setup', now + 180
                for x in self.pair:
                    self.seats[x].proof = http.new_token()
        elif op == 'cancel':
            require(mid in self.ready and self.phase in ('idle', 'setup', 'playing'))
            if self.phase == 'idle':
                self.reset_idle(now)
            elif self.phase == 'setup' and mid in self.claimed:
                self.recent = [dict(round=self.round, pair=self.pair, outcome='no_contest', winner=None,
                                    set_won=False, rotation='none', reason='canceled after handoff',
                                    canceled_by=mid), *self.recent[:4]]
                self.remove([mid], now, True)
                return
            else:
                self.abandon(now)
        elif op == 'pick':
            require(self.phase == 'setup' and mid not in self.started)
            if seat.pick == b['pick']:
                return
            seat.pick = b['pick']
        elif op == 'start':
            require(self.phase == 'setup' and mid in self.claimed and mid not in self.started)
            self.started.append(mid)
            if len(self.started) == 2:
                self.phase, self.deadline = 'playing', now + 1200
        elif op == 'result':
            require(self.phase in ('playing', 'settling'))
            outcome, target = b['outcome'], b['member_id']
            require(target is None or target in self.pair)
            if self.report is None:
                self.play_until = self.deadline
                self.report = (mid, outcome, target)
                self.phase, self.deadline = 'settling', min(self.deadline, now + 12)
            else:
                require(mid != self.report[0])
                if (outcome, target) == self.report[1:] and outcome != 'desync':
                    self.finish(now, outcome, target)
                else:
                    self.finish(now)
        self.revision += 1

    def snapshot(self):
        def member(x):
            s = self.seats[x]
            return dict(id=x, name=s.name, wins=s.wins, streak=s.streak, pick=s.pick)
        return dict(revision=self.revision, round=self.round, host=self.host,
                    members=[member(x) for x in self.line + self.stands], line=self.line[:],
                    stands=self.stands[:], pair=self.pair, next=self.line[2] if len(self.line) > 2 else None,
                    stays=self.stays, best_of=self.best_of, score=self.score[:], phase=self.phase,
                    ready=self.ready[:], started=self.started[:], deadline=self.deadline and int(self.deadline * 1000),
                    closes_at=int(self.closes * 1000), invite_expires_at=int(self.invite_until * 1000),
                    recent=self.recent[:])


class App:
    def __init__(self, clock=time.time, rate_limits=True, max_rooms=256):
        self.max_rooms = max_rooms
        self.next_sweep = clock() + 60
        self.lock, self.clock, self.rate_limits = threading.Lock(), clock, rate_limits
        self.rooms, self.networks, self.salt = {}, {}, secrets.token_bytes(32)

    def limit(self, counters, key, now, window, maximum):
        if self.rate_limits:
            hits = [t for t in counters.get(key, []) if t + window > now]
            if len(hits) >= maximum:
                raise http.LobbyError(429, 'rate_limited', '', {'Retry-After': str(math.ceil(hits[0] + window - now))})
            counters[key] = hits + [now]

    def expire(self, room, now):
        room.expire(now)
        if not room.live(now):
            del self.rooms[room.id]

    def sweep(self, now):
        for room in list(self.rooms.values()):
            self.expire(room, now)
        for key, hits in list(self.networks.items()):
            window = 60 if key[0] == 'join' else 3600
            if hits[-1] + window <= now:
                del self.networks[key]
            elif hits[0] + window <= now:
                self.networks[key] = [t for t in hits if t + window > now]

    def initial_invite(self, member):
        source = bytes.fromhex(http.hash_ip('rotation-create:' + member, self.salt))
        chars = ''.join(ALPHABET[x & 31] for x in source[:10])
        return chars[:5] + '-' + chars[5:]

    def invite(self):
        while True:
            s = ''.join(secrets.choice(ALPHABET) for _ in range(10))
            code = s[:5] + '-' + s[5:]
            if all(r.invite_hash != http.hash_token(code) for r in self.rooms.values()):
                return code

    def enter(self, kind, b, ip, now):
        network = http.hash_ip(ip, self.salt)
        if kind == 'join':
            self.limit(self.networks, (kind, network), now, 60, 10)
        elif ip.startswith('6:'):
            self.limit(self.networks, ('prefix', http.hash_ip(ip[:-2], self.salt)), now, 3600, 24)
            self.limit(self.networks, (kind, network), now, 3600, 3)
        else:
            self.limit(self.networks, (kind, network), now, 3600, 24)

        binding = http.hash_ip(json.dumps(b, sort_keys=True), self.salt)
        r = next((r for r in self.rooms.values() if b['request_id'] in r.requests), None)
        if r:
            self.expire(r, now)
            mid = r.requests[b['request_id']]
            seat = r.seats.get(mid)
            require(r.id in self.rooms and seat and not seat.seq and seat.entry_hash == binding, 'duplicate_request')
            seat.seen = now
        else:
            mid = str(uuid.uuid4())
            if kind == 'create':
                live = sum(any(s.seen + 90 > now for s in room.seats.values())
                           and (room.closes > now or (room.phase in ('playing', 'settling') and room.deadline > now))
                           for room in self.rooms.values())
                if live >= self.max_rooms:
                    raise http.LobbyError(429, 'rate_limited', '', {'Retry-After': '60'})
                r = Room(b, self.initial_invite(mid), now)
                self.rooms[r.id] = r
            else:
                r = next((r for r in self.rooms.values() if r.invite_hash == http.hash_token(b['invite'])), None)
                if r:
                    self.expire(r, now)
                require(r and r.id in self.rooms and now < min(r.invite_until, r.closes), 'join_refused', 404)
                require((r.version, r.build) == (b['version'], b['build']), 'wrong_version', 404)
                require(len(r.seats) < 8, 'room_full', 404)
            r.join(b, now, binding, mid)
        reply = dict(id=r.id, member_id=mid, token=r.seats[mid].rotate(), state=r.snapshot())
        if kind == 'create':
            reply['invite'] = self.initial_invite(mid)
        return reply

    def dispatch(self, kind, rid, req):
        require(not req.query, 'invalid_parameter', 400)
        entry = kind in ('create', 'join')
        if entry:
            require('Authorization' not in req.headers, 'unauthorized', 401)
        else:
            rid = http.parse_lobby_id(rid)
            digest = http.hash_token(http.bearer_token(req.headers, 'seat'))
        b = validate(kind, req)
        if not entry:
            r = self.rooms.get(rid)
            require(r and r.authenticate(digest), 'not_found', 404)
        with self.lock:
            now = self.clock()
            req.server_time = int(now * 1000)
            if entry:
                ip = http.ip_key(req.headers.get('CF-Connecting-IP', req.peer))
                require(ip, 'unavailable', 503)
                return self.enter(kind, b, ip, now)

            r = self.rooms.get(rid)
            require(r, 'not_found', 404)
            mid = r.authenticate(digest)
            require(mid, 'not_found', 404)
            self.expire(r, now)
            require(rid in self.rooms and mid in r.seats, 'not_found', 404)
            seat = r.seats[mid]
            if digest == seat.token_hash:
                seat.previous_hash = None
            if kind == 'poll':
                self.limit(seat.hits, 'poll', now, 2, 2)
                seat.seen = now
                return dict(revision=r.revision) if b['revision'] == r.revision else dict(state=r.snapshot())
            self.limit(seat.hits, 'action', now, 1, 5)
            if kind == 'resume':
                seat.seen = now
                return dict(token=seat.rotate(digest), last_seq=seat.seq, state=r.snapshot())
            require(b['seq'] > seat.seq, 'stale')
            if kind == 'seat':
                r.remove([mid], now)
                if not r.live(now):
                    del self.rooms[rid]
                    return dict(state=None)
                return dict(state=r.snapshot())
            require(b['round'] == r.round and b['pair'] == r.pair, 'stale')
            if kind == 'handoff':
                self.limit(seat.hits, 'handoff', now, 60, 6)
            invite = self.invite() if b.get('op') == 'renew' else None
            reply = r.command(mid, b, now, invite)
            seat.seen, seat.seq = now, b['seq']
            if not r.live(now):
                del self.rooms[rid]
            if reply:
                return reply
            return dict(state=r.snapshot(), **({'invite': invite} if invite else {}))


class Handler(http.Handler):
    server_version = 'RotationStandin/1'

    def log_message(self, *args):
        pass  # Never log paths, headers, bodies or parser diagnostics.

    def read_body_text(self):
        return super().read_body_text().removeprefix('\ufeff')

    def handle_room(self):
        self.consumed = False
        headers = http.json_headers()
        try:
            url = urlsplit(self.path)
            match = re.fullmatch(r'/api/rooms(?:/(join)|/([^/]+)/(poll|resume|action|handoff|seat))?/?', url.path)
            require(match, 'not_found', 404)
            kind = match[1] or match[3] or 'create'
            method = 'DELETE' if kind == 'seat' else 'POST'
            if self.command != method:
                raise http.LobbyError(405, 'method_not_allowed', '', {'Allow': method})
            req = http.Request(self, url.query)
            body = self.server.app.dispatch(kind, match[2], req)
            body['server_time'] = req.server_time
            status = 201 if kind in ('create', 'join') else 200
        except http.LobbyError as error:
            status, body = error.status, {'error': {'code': error.code}}
            headers.update(error.headers)
        except Exception:
            status, body = 502, {'error': {'code': 'upstream_unavailable'}}
        self.respond(status, body, headers)

    do_GET = do_HEAD = do_POST = do_PUT = do_PATCH = do_DELETE = do_OPTIONS = handle_room


class Server(ThreadingHTTPServer):
    allow_reuse_address = False

    def handle_error(self, request, client_address):
        pass  # No tracebacks with request data.

    def service_actions(self):
        app = self.app
        now = app.clock()
        if now >= app.next_sweep and app.lock.acquire(blocking=False):
            try:
                app.sweep(now)
                app.next_sweep = now + 60
            finally:
                app.lock.release()


def make_server(port=0, clock=time.time, rate_limits=True, max_rooms=256):
    server = Server(('127.0.0.1', port), Handler)
    server.app = App(clock, rate_limits, max_rooms)
    return server


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port', type=int, default=8791)
    parser.add_argument('--no-rate-limits', action='store_true')
    parser.add_argument('--max-rooms', type=int, default=256)
    args = parser.parse_args()
    if not 1 <= args.max_rooms <= 2147483647:
        parser.error('--max-rooms must be a positive 32-bit integer')
    with make_server(args.port, rate_limits=not args.no_rate_limits, max_rooms=args.max_rooms) as server:
        print(f'Rotation rooms on 127.0.0.1:{server.server_port}', flush=True)
        server.serve_forever()
