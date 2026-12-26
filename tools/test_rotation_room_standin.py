"""Offline contract, privacy and the eleven client rotation_lobby rule cases."""
import io
import json
import re
import threading
import unittest
import uuid
from concurrent.futures import ThreadPoolExecutor
from contextlib import redirect_stderr, redirect_stdout
from http.client import HTTPConnection
from itertools import permutations, product
from pathlib import Path

import rotation_room_standin as net

ROOT = Path(__file__).resolve().parents[1]
CONTRACT = json.loads((ROOT / 'tools/rotation-room-contract.json').read_text('utf-8'))
PATTERNS = dict(uuid=net.http.UUID_RE, token=net.http.TOKEN_RE, invite=net.INVITE, hash=re.compile('[a-f0-9]{64}'))


class RotationTest(unittest.TestCase):
    def test_every_set(self):
        for best, target in ((1, 1), (3, 2), (5, 3)):
            for order, sit, loser in product(permutations(range(3)), (False, True), (False, True)):
                line = list(order[:2] if sit else order)
                for length in range(1, best + 1):
                    for games in product((0, 1), repeat=length):
                        before, winner = games[:-1], games[-1]
                        score = [before.count(0), before.count(1)]
                        if max(score) >= target:
                            continue
                        new, result, won = net.advance(line, score, winner, loser, best)
                        if games.count(winner) < target:
                            self.assertEqual((new, result, won), (line, [games.count(0), games.count(1)], False))
                        else:
                            stay = winner ^ loser
                            expected = line if sit else [line[stay], line[2], line[1 - stay]]
                            self.assertEqual((new, result, won), (expected, [0, 0], True))

    def test_four_to_eight_seats(self):
        for size in range(4, 9):
            order = list(reversed(range(size)))
            for end, winner, loser in product(range(2, size + 1), (0, 1), (False, True)):
                line = order[:end]
                new, score, won = net.advance(line, [0, 0], winner, loser, 3)
                self.assertEqual((new, score[winner], won), (line, 1, False))
                new, score, won = net.advance(new, score, winner, loser, 3)
                stay = winner ^ loser
                expected = line if end == 2 else [line[stay], *order[2:end], line[1 - stay]]
                self.assertEqual((new + order[end:], score, won), (expected + order[end:], [0, 0], True))

    def test_no_agreed_winner(self):
        for invalid in (-3, -2, -1, 2):
            with self.assertRaises(ValueError):
                net.advance([0, 1, 2], [0, 0], invalid, False, 1)


class Client(unittest.TestCase):
    def setUp(self):
        self.now = 1700000000
        self.server = net.make_server(clock=lambda: self.now)
        thread = threading.Thread(target=self.server.serve_forever, args=(0.02,), daemon=True)
        thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(thread.join)
        self.addCleanup(self.server.shutdown)
        self.rid = None

    def send(self, endpoint, body, auth=None, status=None, suffix='', headers=None):
        spec = CONTRACT['endpoints'][endpoint]
        path = spec['path'].replace('{id}', self.rid or '') + suffix
        head = {'Content-Type': 'application/json', **(headers or {})}
        if auth:
            head['Authorization'] = 'Bearer ' + auth
        conn = HTTPConnection('127.0.0.1', self.server.server_port, timeout=5)
        try:
            conn.request(spec['method'], path, body if isinstance(body, bytes) else json.dumps(body).encode(), head)
            response = conn.getresponse()
            self.assertEqual(response.getheader('Cache-Control'), 'no-store')
            self.assertEqual(response.getheader('Content-Type'), 'application/json; charset=utf-8')
            self.assertIsNone(response.getheader('Access-Control-Allow-Origin'))
            if response.status == 429:
                self.assertGreater(int(response.getheader('Retry-After')), 0)
            if status != 'any':
                self.assertEqual(response.status, status or spec['status'], endpoint)
            return json.loads(response.read())
        finally:
            conn.close()


class ContractTest(Client):
    def test_contract_and_no_request_logs(self):
        saved = {'state': {}}

        def resolve(x):
            if isinstance(x, dict):
                return {k: resolve(v) for k, v in x.items()}
            if isinstance(x, list):
                return [resolve(v) for v in x]
            return saved[x[1:]] if isinstance(x, str) and x.startswith('$') else x

        output = io.StringIO()
        with redirect_stdout(output), redirect_stderr(output):
            for i, step in enumerate(CONTRACT['steps']):
                if 'advance' in step:
                    self.now += step['advance']
                    continue
                data = self.send(step['endpoint'], resolve(step['body']), resolve(step.get('auth')), step.get('status'))
                self.assertEqual(set(data), set(step['reply']), i)
                reply = step['reply'].copy()
                for field, val in reply.items():
                    if isinstance(val, str) and val.startswith('@'):
                        kind, alias = val[1:].split(':')
                        self.assertTrue(bool(PATTERNS[kind].fullmatch(data[field])), i)
                        saved[alias] = reply[field] = data[field]
                self.rid = saved['id']
                saved['state'].update(resolve(step.get('patch', {})))
                self.assertTrue(data == resolve(reply), f'contract step {i}')
            self.assertFalse(self.server.app.rooms)
            self.send('create', {saved['invite']: saved['at']}, status=400)
        self.assertFalse(output.getvalue())
        self.assertTrue(saved['resumed'] != saved['bt'] and saved['invite'] != saved['new'])
        for x in 'ab':
            self.assertTrue(net.http.hash_token(saved[x+'proof']) == saved[x+'hash'])

    def test_bodies_network_limits_and_restart(self):
        def entry():
            return {**CONTRACT['steps'][0]['body'], 'request_id': str(uuid.uuid4())}
        for status, fields in [(400, {'name': 'A#123'}), (400, {'name': []}), (400, {'uid': 1}),
                               (400, {'connect_code': 'ア' * 7 + '#1234'}), (413, {'name': 'x' * 1024})]:
            self.send('create', {**entry(), **fields}, status=status)
        self.send('create', entry(), status=415, headers={'Content-Type': 'text/plain'})
        self.send('create', entry(), status=400, suffix='?extra=x')
        for i in range(4):
            self.send('create', entry(), status=429 if i == 3 else 201,
                      headers={'CF-Connecting-IP': f'2001:db8::{i}'})
        self.now += 3600
        a = self.send('create', entry())
        self.rid = a['id']
        self.server.app = net.App(clock=lambda: self.now)
        self.send('poll', {'revision': 0}, a['token'], 404)


class RoomTest(Client):
    def setUp(self):
        super().setUp()
        self.server.app.rate_limits = False
        self.room()

    def room(self):
        self.tokens, self.seq = {}, {}
        self.a, self.b, self.c = (self.enter(x) for x in 'ABC')

    def enter(self, name, status=201):
        body = dict(request_id=str(uuid.uuid4()), name=name, version='3.7.0', build='retail',
                    connect_code=name + '#101')
        if name == 'A':
            data = self.send('create', body)
            self.rid, self.invite = data['id'], data['invite']
        else:
            data = self.send('join', dict(body, invite=self.invite), status=status)
            if status != 201:
                return
        mid = data['member_id']
        self.tokens[mid], self.seq[mid], self.state = data['token'], 0, data['state']
        return mid

    def call(self, mid, op, status=200, **kwargs):
        self.seq[mid] += 1
        body = dict(seq=self.seq[mid])
        if op != 'seat':
            body.update(round=self.state['round'], pair=self.state['pair'])
        if op not in ('seat', 'handoff'):
            body['op'] = op
            op = 'action'
        data = self.send(op, {**body, **kwargs}, self.tokens[mid], status)
        if 'state' in data:
            self.state = data['state']
        return data

    def poll(self, mid, status=200):
        data = self.send('poll', {'revision': 0}, self.tokens[mid], status)
        if status == 200:
            self.state = data['state']
        return data.get('state')

    def edit(self, loser=False, best=3, status=200):
        self.call(self.a, 'edit', status, stays='loser' if loser else 'winner', best_of=best)

    def ready(self):
        self.call(self.a, 'ready')
        self.call(self.a, 'ready', 409)
        self.assertEqual(self.state['phase'], 'idle')
        self.call(self.b, 'ready')
        self.assertEqual(self.state['phase'], 'setup')

    def start(self):
        self.call(self.a, 'start', 409)
        for mid in (self.a, self.b):
            self.call(mid, 'handoff')
            self.call(mid, 'start')
            self.assertEqual(self.state['phase'], 'setup' if mid == self.a else 'playing')

    def result(self, mid, value, status=200):
        outcome, target = (value, None) if value in ('tie', 'desync') else ('win', value)
        if isinstance(value, tuple):
            outcome, target = value
        self.call(mid, 'result', status, outcome=outcome, member_id=target)

    def game(self, first, second):
        self.ready()
        self.start()
        old = self.state['round']
        self.call(self.a, 'score', 400)
        self.result(self.a, first)
        self.call(self.b, 'cancel', 409)
        if second is None:
            self.now += 12
            self.poll(self.c)
        else:
            self.result(self.b, second)
        self.assertEqual(self.state['phase'], 'idle')
        self.call(self.b, 'ready', 409, round=old)
        self.call(self.b, 'result', 409, round=old, outcome='tie', member_id=None)

    def test_F1_edit_preserves_disputes_and_stalls(self):
        for dispute in (True, False):
            with self.subTest(dispute=dispute):
                self.room()
                for _ in range(2):
                    if dispute:
                        self.game(self.a, self.b)
                    else:
                        self.ready()
                        self.call(self.a, 'cancel')
                    self.edit(best=1)
                self.assertEqual(self.state['line'], [self.c, self.a, self.b])

    def test_F2_idle_clock(self):
        for edit in (False, True):
            with self.subTest(edit=edit):
                self.room()
                if edit:
                    self.call(self.a, 'sit_out')
                    self.call(self.a, 'rejoin')
                x, y = self.state['pair']
                self.call(x, 'ready')
                self.now += 85 if edit else 80
                for mid in self.tokens:
                    self.poll(mid)
                if edit:
                    self.edit(best=1)
                else:
                    self.call(x, 'cancel')
                self.call(x, 'ready')
                self.now += 5 if edit else 10
                self.assertEqual(self.poll(x)['stands'], [y])

    def test_F3_claimed_cancel(self):
        self.ready()
        before = self.state['round']
        self.call(self.a, 'handoff')
        self.call(self.a, 'cancel')
        s = self.poll(self.b)
        self.assertEqual((s['stands'], s['pair']), ([self.a], [self.b, self.c]))
        self.assertEqual(s['recent'][0], dict(round=before, pair=[self.a, self.b], outcome='no_contest',
                         reason='canceled after handoff', canceled_by=self.a, winner=None, set_won=False, rotation='none'))
        self.call(self.a, 'rejoin')
        self.assertEqual(self.state['line'], [self.b, self.c, self.a])

    def test_F4_auth_before_expiry(self):
        self.server.service_actions = lambda: None  # isolate request work from the scheduled sweep
        self.now += 91
        self.send('poll', {'revision': 0}, net.http.new_token(), 404)
        self.assertIn(self.rid, self.server.app.rooms)
        self.poll(self.a, 404)
        self.assertNotIn(self.rid, self.server.app.rooms)

    def test_F5_poll_jitter(self):
        self.server.app.rate_limits = True
        self.call(self.a, 'ready')
        for i in range(20):
            self.now += 1.95 if i % 2 == 0 else 2.05
            self.poll(self.a)
        self.poll(self.a)
        self.poll(self.a, 429)

    def test_F5_documented_intervals_with_limits(self):
        self.server.app.rate_limits = True
        intervals = CONTRACT['limits']['poll_seconds']

        def tick(phase):
            self.now += intervals[phase]
            for mid in (self.a, self.b):
                self.poll(mid)

        tick('idle')
        self.poll(self.c)
        self.call(self.a, 'ready')
        tick('fighter_one_ready')
        self.call(self.b, 'ready')
        for _ in range(4):
            tick('fighter_setup')
        self.poll(self.c)
        self.start()
        for _ in range(2):
            for _ in range(3):
                self.now += intervals['others']
                self.poll(self.c)
            self.assertEqual(3 * intervals['others'], intervals['fighter_playing'])
            self.poll(self.a)
            self.poll(self.b)
        self.result(self.a, self.a)
        tick('fighter_settling')
        self.result(self.b, self.a)
        self.assertEqual(self.state['pair'], [self.a, self.c])

    def test_F6_handoff_retry(self):
        self.ready()
        first = self.call(self.a, 'handoff')
        again = self.call(self.a, 'handoff')
        self.assertTrue(first == again)
        self.call(self.a, 'handoff', 409, seq=self.seq[self.a])

    def test_F6_resume_grace(self):
        old = self.tokens[self.a]
        lost = self.send('resume', {}, old)['token']
        self.poll(self.a)
        current = self.send('resume', {}, old)['token']
        self.send('poll', {'revision': 0}, lost, 404)
        self.send('poll', {'revision': 0}, current)
        self.poll(self.a, 404)

    def test_F6_entry_retry(self):
        for endpoint in ('create', 'join'):
            body = dict(CONTRACT['steps'][0]['body'], request_id=str(uuid.uuid4()))
            if endpoint == 'join':
                body['invite'] = first['invite']
            first = self.send(endpoint, body)
            self.rid = first['id']
            retry = self.send(endpoint, body)
            self.assertTrue(first['token'] != retry['token'])
            self.assertTrue({**first, 'token': retry['token']} == retry)
            self.send(endpoint, dict(body, connect_code='Z#1'), status=409)
            self.send('poll', {'revision': 0}, first['token'], 404)
            self.send('action', dict(op='sit_out', seq=1, round=retry['state']['round'],
                                     pair=retry['state']['pair']), retry['token'])
            self.send(endpoint, body, status=409)

    def test_F7_playing_cancel(self):
        for _ in range(2):
            self.ready()
            self.start()
            self.call(self.a, 'cancel')
            self.assertEqual(self.state['phase'], 'idle')
        self.assertEqual(self.state['line'], [self.c, self.a, self.b])
        self.assertFalse(self.state['recent'])

    def test_F8_network_caps(self):
        self.server.app.rate_limits = True

        def create(ip, status=201):
            self.send('create', dict(CONTRACT['steps'][0]['body'], request_id=str(uuid.uuid4())),
                      headers={'CF-Connecting-IP': ip}, status=status)
        for i in range(24):
            create(f'2001:db8:0:{i:x}::1')
        create('2001:db8:0:ff::2', 429)
        create('2001:db8:0:100::1')
        for _ in range(24):
            create('100.64.0.1')
        create('::ffff:100.64.0.1', 429)

    def test_F8_live_cap(self):
        self.server.app.rate_limits = True
        self.server.app.max_rooms = 1
        self.send('create', CONTRACT['steps'][0]['body'], status=429)
        self.now += 91
        self.send('create', CONTRACT['steps'][0]['body'])

    def test_F9_timeout_idle_floor(self):
        self.ready()
        self.start()
        deadline = self.state['deadline']
        self.result(self.a, self.a)
        for _ in range(12):
            self.now += 10
            for mid in self.tokens:
                self.poll(mid)
        self.assertEqual(self.state['recent'][0]['outcome'], 'no_contest')
        self.assertEqual(self.state['pair'], [self.a, self.b])
        self.assertEqual(self.state['deadline'], deadline)
        self.assertFalse(self.state['stands'])
        self.call(self.b, 'result', 409, round=self.state['round'] - 1, outcome='win', member_id=self.b)
        self.ready()
        self.start()
        for _ in range(20):
            self.now += 60
            for mid in self.tokens:
                self.poll(mid)
        self.assertEqual(self.state['deadline'], (self.now + 90) * 1000)

    def test_invite_aliases_before_counting(self):
        self.server.app.rate_limits = True
        self.server.app.rooms[self.rid].invite_hash = net.http.hash_token('01ABC-1XY90')
        body = dict(CONTRACT['steps'][0]['body'], invite='oiabc-LxY9O')
        for _ in range(11):
            self.send('join', dict(body, invite='oiabc-UxY9O'), status=400)
        self.assertEqual(self.send('join', body)['id'], self.rid)

    def test_F10_wire(self):
        raw = b'\xef\xbb\xbf' + json.dumps(CONTRACT['steps'][0]['body']).encode()
        self.assertEqual(self.send('create', raw)['server_time'], self.now * 1000)
        self.edit(best=3.0)
        self.ready()
        self.call(self.a, 'pick', pick=2.0, seq=8.0)
        self.assertIs(type(self.state['best_of']), int)
        self.assertIs(type(self.state['members'][0]['pick']), int)
        self.assertIs(type(self.send('resume', {}, self.tokens[self.a])['last_seq']), int)
        self.send('create', {}, suffix='/bad/path', status=404)
        self.server.app.dispatch = lambda *args: 1 / 0
        self.assertEqual(self.send('create', {}, status=502)['error']['code'], 'upstream_unavailable')

    def test_F11_sweep_skips_busy_store(self):
        self.now += 91
        with self.server.app.lock:
            worker = threading.Thread(target=self.server.service_actions)
            worker.start()
            worker.join(timeout=1)
            self.assertFalse(worker.is_alive())
        self.server.service_actions()
        self.assertFalse(self.server.app.rooms)

    def test_F12_names_and_order(self):
        self.enter('B')
        self.enter('B')
        self.assertEqual([m['name'] for m in self.state['members']], ['A', 'B', 'C', 'B.2', 'B.3'])
        self.call(self.a, 'sit_out')
        self.call(self.a, 'rejoin')
        self.now += 80
        for mid in self.tokens:
            self.poll(mid)
        self.now += 10
        self.assertEqual(self.poll(self.a)['stands'], [self.b, self.c])
        self.call(self.b, 'seat')
        self.assertEqual(self.state['stands'], [self.c])
        self.assertEqual(self.state['line'], list(self.tokens)[3:] + [self.a])

    def test_identical_snapshots(self):
        self.ready()
        self.call(self.a, 'pick', pick=2)
        self.call(self.b, 'pick', pick=9)
        self.start()
        expected = self.state
        for mid in self.tokens:
            self.assertEqual(self.poll(mid), expected)
        self.assertEqual([x['pick'] for x in expected['members']], [2, 9, None])
        self.assertFalse({'stocks', 'percent', 'report', 'connect_code'} & set(expected))

    def test_set_lock_and_authority(self):
        self.call(self.c, 'edit', 403, stays='winner', best_of=3)
        self.edit(best=4, status=400)
        self.call(self.a, 'ready')
        self.edit(True)
        self.assertFalse(self.state['ready'])
        for i in range(2):
            self.ready()
            self.call(self.a, 'sit_out', 409)
            self.start()
            self.result(self.c, self.a, 403)
            self.edit(status=409)
            self.result(self.b, self.a)
            self.result(self.b, self.b, 409)
            self.assertEqual(self.state['members'][0]['wins'], 0)
            self.result(self.a, self.a)
            if not i:
                self.edit(status=409)
                self.assertEqual(self.state['line'], [self.a, self.b, self.c])
        self.assertEqual(self.state['line'], [self.b, self.c, self.a])
        self.assertEqual([m['streak'] for m in self.state['members']], [0, 0, 1])
        self.edit()

    def test_tie_preserves_game_and_breaks_retry_run(self):
        self.edit()
        self.game(self.b, self.b)
        self.game(self.a, self.b)
        self.game('tie', 'tie')
        self.game(self.b, None)
        self.assertEqual([x['outcome'] for x in self.state['recent']], ['no_contest', 'tie', 'no_contest', 'win'])
        self.assertEqual(self.state['score'], [0, 1])
        self.assertEqual(self.state['line'], [self.a, self.b, self.c])
        self.assertFalse(any(m['wins'] for m in self.state['members']))

    def test_forfeit_overrides_loser_stays(self):
        self.edit(True)
        self.game(self.b, self.b)
        self.game(('quit', self.a), ('quit', self.a))
        self.assertEqual(self.state['line'], [self.b, self.c, self.a])
        self.assertEqual(self.state['members'][0]['wins'], 1)
        self.assertEqual(self.state['members'][0]['streak'], 1)
        self.assertEqual(self.state['recent'][0]['winner'], self.b)

    def test_forfeit_only_credits_one_game(self):
        self.edit()
        self.call(self.c, 'sit_out')
        self.game(('quit', self.b), ('quit', self.b))
        self.assertEqual(self.state['score'], [1, 0])
        self.call(self.c, 'rejoin')
        self.game(('quit', self.a), ('quit', self.a))
        self.assertEqual(self.state['score'], [0, 0])
        self.assertFalse(any(m['wins'] for m in self.state['members']))
        self.assertEqual(self.state['line'], [self.b, self.c, self.a])

    def test_unscored_rounds_and_stale_packets(self):
        for value in ('other', 'tie', 'desync', 'quit', None):
            self.room()
            d = self.enter('D')
            second = {'other': self.b, 'quit': ('quit', self.b)}.get(value, value)
            self.game(self.a, second)
            self.assertEqual(self.state['line'], [self.a, self.b, self.c, d])
            self.assertEqual(self.state['recent'][0]['rotation'], 'none')
            self.game(self.a, second)
            self.assertEqual(self.state['line'], [self.c, d, self.a, self.b])
            self.assertEqual(self.state['recent'][0]['rotation'], 'both')
            self.assertFalse(any(m['wins'] for m in self.state['members']))
            self.call(self.c, 'ready')
            self.call(d, 'ready')

    def test_stands_and_full_room(self):
        self.call(self.c, 'sit_out')
        d, e, *_ = [self.enter(x) for x in 'DEFGH']
        self.enter('I', 404)
        self.call(d, 'sit_out')
        self.call(e, 'sit_out')
        self.call(d, 'rejoin')
        self.assertEqual(self.state['line'][-1], d)
        self.assertEqual(self.state['stands'], [self.c, e])
        self.ready()
        self.call(self.c, 'seat')
        self.assertEqual(self.state['phase'], 'setup')
        self.call(self.b, 'cancel')
        self.assertEqual(self.state['phase'], 'idle')

    def test_owner_and_fighter_departures(self):
        for phase, owner in product(('idle', 'setup', 'playing', 'settling'), (True, False)):
            self.room()
            if phase != 'idle':
                self.ready()
            if phase in ('playing', 'settling'):
                self.start()
            if phase == 'settling':
                self.result(self.b, self.a)
            self.assertEqual(self.state['phase'], phase)
            remaining = self.b if owner else self.a
            self.call(self.a if owner else self.b, 'seat')
            self.assertEqual(self.state['host'], remaining)
            self.assertEqual(self.state['line'], [remaining, self.c])
            self.assertEqual(self.state['phase'], 'idle')
            self.assertFalse(self.state['ready'] or self.state['recent'] or self.state['members'][0]['wins'])
            self.call(remaining, 'ready')
            self.call(self.c, 'ready')
            self.assertEqual(self.state['phase'], 'setup')

    def test_host_waits_and_cancel_invalidates_both_proofs(self):
        self.call(self.a, 'sit_out')
        self.call(self.b, 'ready')
        self.call(self.c, 'ready')
        old = self.state['round']
        self.call(self.a, 'handoff', 403)
        self.call(self.c, 'cancel')
        for mid in (self.b, self.c):
            self.call(mid, 'handoff', 409, round=old)
            self.call(mid, 'handoff', 409)
        self.assertFalse(any('#' in json.dumps(self.poll(x)) for x in self.tokens))

    def test_race_for_handoff_and_last_seat(self):
        self.ready()
        with ThreadPoolExecutor(2) as pool:
            def claim(seq):
                return self.send('handoff', dict(seq=seq, round=self.state['round'], pair=self.state['pair']),
                                 self.tokens[self.a], 'any')
            self.assertEqual(sum('connect_code' in x for x in pool.map(claim, [10, 10])), 1)
            for name in 'DEFG':
                self.enter(name)

            def join(name):
                return self.send('join', dict(request_id=str(uuid.uuid4()), name=name, build='retail',
                                 version='3.7.0', invite=self.invite, connect_code=name+'#101'), status='any')
            self.assertEqual(sum('token' in x for x in pool.map(join, 'HI')), 1)
        self.assertEqual(len(self.poll(self.c)['members']), 8)

    def test_missed_polls_void_play_and_preserve_completed_sets(self):
        self.game(self.a, self.a)
        self.call(self.a, 'ready')
        self.call(self.c, 'ready')
        for x in (self.a, self.c):
            self.call(x, 'handoff')
            self.call(x, 'start')
        self.now += 89
        self.poll(self.a)
        self.poll(self.b)
        self.now += 1
        self.poll(self.c, 404)
        s = self.poll(self.a)
        self.assertEqual((s['phase'], s['pair'], s['members'][0]['wins']), ('idle', [self.a, self.b], 1))
        self.assertEqual(len(s['recent']), 1)

    def test_join_on_empty_line_changes_round(self):
        for mid in self.tokens:
            self.call(mid, 'sit_out')
        before = self.state['round']
        d = self.enter('D')
        self.assertEqual(self.state['round'], before + 1)
        self.assertEqual(self.state['pair'], [d])

    def test_idle_timeout_and_repeated_setup_stalls(self):
        self.call(self.a, 'ready')
        self.now += 60
        for x in self.tokens:
            self.poll(x)
        self.now += 30
        self.assertEqual(self.poll(self.c)['stands'], [self.b])
        self.call(self.b, 'rejoin')
        for _ in range(2):
            self.call(self.a, 'ready')
            self.call(self.c, 'ready')
            for _ in range(3):
                self.now += 60
                for x in self.tokens:
                    self.poll(x)
        self.assertEqual(self.state['line'], [self.b, self.a, self.c])
        self.assertFalse(self.state['recent'])


if __name__ == '__main__':
    unittest.main()
