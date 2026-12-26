"""Exercise every legal series, including deciding games on either side."""
from itertools import permutations, product
from unittest import TestCase, main
from unittest.mock import Mock, patch

import rotation_lobby as net
from rotation_lobby import advance


class RotationTest(TestCase):
    def test_every_set(self):
        for best_of, target in ((1, 1), (3, 2), (5, 3)):
            for order, stands, loser in product(permutations(range(3)), (False, True), (False, True)):
                for length in range(1, best_of + 1):
                    for games in product((0, 1), repeat=length):
                        before, winner = games[:-1], games[-1]
                        if max(before.count(0), before.count(1)) >= target:
                            continue
                        history = "".join(map(str, before))
                        seats, record = advance(order, history, winner, 2 if stands else 3, loser, best_of)
                        if games.count(winner) < target:
                            self.assertEqual((seats, record), (order, history + str(winner)))
                        else:
                            self.assertEqual(record, "")
                            won, lost, waiting = order[winner], order[1-winner], order[2]
                            rotated = (lost, waiting, won) if loser else (won, waiting, lost)
                            self.assertEqual(seats, order if stands else rotated)

    def test_four_to_eight_seats(self):
        for size in range(4, 9):
            order = tuple(reversed(range(size)))
            for end, winner, loser in product(range(2, size+1), (0, 1), (False, True)):
                with self.subTest(size=size, end=end, winner=winner, loser_stays=loser):
                    # One game in a best of three cannot move anyone.
                    self.assertEqual(advance(order, "", winner, end, loser, 3), (order, str(winner)))
                    seats, history = advance(order, str(winner), winner, end, loser, 3)
                    self.assertEqual(history, "")
                    if end == 2:
                        self.assertEqual(seats, order)
                        continue
                    won, lost = order[winner], order[1-winner]
                    self.assertEqual(seats[:2], (lost if loser else won, order[2]))
                    self.assertEqual(seats[2:end], (*order[3:end], won if loser else lost))
                    self.assertEqual(seats[end:], order[end:])

    def test_no_agreed_winner(self):
        for invalid in (-3, -2, -1, 2):
            with self.assertRaises(ValueError):
                advance((0, 1, 2), "", invalid, 3, False, 1)


class RoomTest(TestCase):
    def setUp(self):
        self.room = net.Room(2480, b"3.7.0")
        writer = Mock()
        writer.transport.get_write_buffer_size.return_value = 0
        writer.is_closing.return_value = False
        self.a, self.b, self.c = (net.Player(i, name, writer) for i, name in enumerate((b"Ana", b"Ben", b"Cal"), 1))
        for member in (self.a, self.b, self.c):
            self.assertTrue(self.room.join(member))

    def act(self, p, op, value=0):
        return self.room.act(p, op, value, self.room.round)

    def start(self):
        self.assertTrue(self.act(self.a, net.READY))
        self.assertFalse(self.act(self.a, net.READY))
        self.assertEqual(self.room.phase, net.IDLE)
        self.assertTrue(self.act(self.b, net.READY))
        self.assertEqual(self.room.phase, net.SELECT)

    def play(self):
        self.assertTrue(self.act(self.b, net.START))
        self.assertFalse(self.act(self.b, net.START))
        self.assertEqual(self.room.phase, net.SELECT)
        self.assertTrue(self.act(self.a, net.START))
        self.assertEqual(self.room.phase, net.PLAY)

    def test_play_requires_two_starts_and_expires(self):
        with patch.object(net, "monotonic", return_value=1) as clock:
            self.start()
            number = self.room.round
            for op in (net.SCORE, net.RESULT):
                self.assertFalse(self.act(self.a, op))
            self.play()
            clock.return_value = 1200
            self.assertTrue(self.act(self.a, net.RESULT))
            self.assertFalse(self.act(self.a, net.SCORE))
            clock.return_value = 1201
            self.assertFalse(self.room.act(self.b, net.RESULT, 0, number))
            self.assertEqual(self.room.notice, b"No contest: replay")
            self.assertEqual(self.a.wins, 0)
            self.start()
            self.play()
            clock.return_value += 1200
            self.assertFalse(self.act(self.a, net.RESULT))
            self.assertEqual(self.room.phase, net.IDLE)
            self.assertEqual(self.room.notice, b"No contest: pair to back")

    def test_slow_reader_never_forfeits(self):
        self.start()
        self.play()
        self.b.writer = Mock()
        self.b.writer.transport.get_write_buffer_size.return_value = 65537
        for damage in range(1, 1601):
            self.assertTrue(self.room.act(self.a, net.SCORE, 0, self.room.round, (4, 3, 0, damage)))
            self.room.broadcast(scores_only=True)
        self.b.writer.close.assert_not_called()
        self.assertEqual(self.c.writer.write.call_count, 1600)
        self.room.broadcast()
        self.b.writer.close.assert_called_once()
        self.room.remove(self.b, dropped=True)
        self.assertEqual((self.room.phase, self.a.wins, self.a.streak), (net.IDLE, 0, 0))
        self.assertIn(b"No contest", self.room.notice)

    def test_identical_snapshots(self):
        self.start()
        self.act(self.a, net.PICK, 2)
        self.act(self.b, net.PICK, 9)
        self.play()
        self.room.act(self.a, net.SCORE, 0, self.room.round, (4, 1, 17, 228))
        self.room.broadcast()
        packets = [call.args[0] for call in self.a.writer.write.call_args_list]
        self.assertEqual(len(packets), 3)
        for i, packet in enumerate(packets):
            self.assertEqual(len(packet), 196)
            self.assertEqual(packet[13], i)
            self.assertEqual(packet[:13]+packet[14:], packets[0][:13]+packets[0][14:])
            self.assertEqual(packet[20:26], bytes((4, 1, 0, 17, 0, 228)))
            self.assertEqual((packet[40], packet[57]), (2, 9))

    def test_set_lock_and_authority(self):
        self.assertFalse(self.act(self.c, net.RULE, 1))
        self.assertFalse(self.act(self.a, net.LENGTH, 4))
        self.assertTrue(self.act(self.a, net.RULE, 1))
        self.assertTrue(self.act(self.a, net.LENGTH, 3))
        for i in range(2):
            self.start()
            self.assertFalse(self.act(self.a, net.WATCH))
            self.assertFalse(self.act(self.c, net.RESULT, 0))
            self.assertFalse(self.act(self.a, net.LENGTH, 1))
            self.assertFalse(self.act(self.b, net.RESULT, 0))
            self.play()
            self.assertTrue(self.act(self.b, net.RESULT, 0))
            self.assertFalse(self.act(self.b, net.RESULT, 1))
            self.assertEqual(self.a.wins, 0)
            self.assertTrue(self.act(self.a, net.RESULT, 0))
            if not i:
                self.assertFalse(self.act(self.a, net.RULE, 0))
                self.assertEqual(self.room.order, (self.a, self.b, self.c))
        self.assertEqual(self.room.order, (self.b, self.c, self.a))
        self.assertEqual((self.a.wins, self.a.streak, self.b.streak), (1, 1, 0))
        self.assertTrue(self.act(self.a, net.RULE, 0))

    def game(self, first, second):
        self.start()
        self.play()
        number = self.room.round
        self.assertFalse(self.act(self.b, net.SCORE))
        self.assertTrue(self.room.act(self.a, net.SCORE, 0, number, (4, 3, 42, 19)))
        self.assertEqual(self.room.score, (4, 3, 42, 19))
        self.assertTrue(self.act(self.a, net.RESULT, first))
        self.assertFalse(self.act(self.b, net.CANCEL))
        if second is None:
            self.room.expire(number)
        else:
            self.assertTrue(self.act(self.b, net.RESULT, second))
        self.assertEqual(self.room.phase, net.IDLE)
        self.assertFalse(self.room.act(self.b, net.READY, 0, number))
        self.assertFalse(self.room.act(self.b, net.RESULT, 1, number))

    def test_tie_preserves_game_and_breaks_retry_run(self):
        self.act(self.a, net.LENGTH, 3)
        self.game(1, 1)
        self.game(0, 1)
        self.game(net.TIE, net.TIE)
        self.assertEqual(self.room.notice, b"Tie: replay")
        self.game(1, None)
        self.assertEqual(self.room.notice, b"No contest: replay")
        self.assertEqual(self.room.history, "1")
        self.assertEqual(self.room.order, (self.a, self.b, self.c))
        self.assertEqual((self.a.wins, self.b.wins), (0, 0))

    def test_forfeit_overrides_loser_stays(self):
        self.act(self.a, net.RULE, 1)
        self.act(self.a, net.LENGTH, 3)
        self.game(1, 1)
        self.game(net.QUIT_0, net.QUIT_0)
        self.assertEqual((self.b.wins, self.b.streak), (1, 1))
        self.assertEqual(self.room.order, (self.b, self.c, self.a))
        self.assertEqual(self.room.notice, b"Ana left: Ben wins")

    def test_forfeit_only_credits_one_game(self):
        self.act(self.a, net.LENGTH, 3)
        self.act(self.c, net.WATCH)
        self.game(net.QUIT_1, net.QUIT_1)
        self.assertEqual((self.a.wins, self.room.history), (0, "0"))
        self.act(self.c, net.LINE)
        self.game(net.QUIT_0, net.QUIT_0)
        self.assertEqual((self.b.wins, self.room.history), (0, ""))
        self.assertEqual(self.room.order, (self.b, self.c, self.a))

    def test_unscored_rounds_and_stale_packets(self):
        for result in (1, 255, 254, 253, None):
            self.setUp()
            extra = net.Player(4, b"Dan", self.a.writer)
            self.room.join(extra)
            number = self.room.round
            self.game(0, result)
            self.assertEqual((self.room.phase, self.a.wins, self.room.history), (net.IDLE, 0, ""))
            self.assertEqual(self.room.order, (self.a, self.b, self.c, extra))
            self.assertEqual(self.room.notice, b"No contest: replay")
            self.game(0, result)
            self.assertEqual(self.room.notice, b"No contest: pair to back")
            self.assertEqual(self.room.order, (self.c, extra, self.a, self.b))
            self.room.expire(number)
            self.assertTrue(self.act(self.c, net.READY) and self.act(extra, net.READY))

    def test_stands_and_full_room(self):
        more = [net.Player(i, b"guest", None) for i in range(4, 9)]
        self.assertTrue(self.act(self.c, net.WATCH))
        for p in more:
            self.assertTrue(self.room.join(p))
        self.assertFalse(self.room.join(net.Player(9, b"full", None)))
        self.assertTrue(self.act(more[0], net.WATCH))
        self.assertTrue(self.act(more[1], net.WATCH))
        self.assertTrue(self.act(more[0], net.LINE))
        self.assertEqual(self.room.order[self.room.end-1:], (more[0], self.c, more[1]))
        self.start()
        self.room.remove(self.c)
        self.assertEqual(self.room.phase, net.SELECT)
        self.assertTrue(self.act(self.b, net.CANCEL))
        self.assertEqual(self.room.phase, net.IDLE)

    def test_owner_and_fighter_departures(self):
        for phase in (net.IDLE, net.SELECT, net.PLAY, net.FINISH):
            for host_leaves in (True, False):
                self.setUp()
                if phase:
                    self.start()
                if phase >= net.PLAY:
                    self.play()
                if phase == net.FINISH:
                    self.act(self.b, net.RESULT, 0)
                self.assertEqual(self.room.phase, phase)
                self.room.remove(self.a if host_leaves else self.b)
                remaining = self.b if host_leaves else self.a
                forfeited = phase in (net.PLAY, net.FINISH)
                self.assertEqual(remaining.wins, int(forfeited))
                if forfeited:
                    self.room.broadcast()
                    expected = b"Ana left: Ben wins" if host_leaves else b"Ben left: Ana wins"
                    self.assertEqual(self.a.writer.write.call_args.args[0][-32:].rstrip(b"\0"), expected)
                self.assertEqual(self.room.owner, remaining)
                self.assertEqual(self.room.order, (remaining, self.c))
                self.assertEqual(self.room.phase, net.IDLE)
                self.assertFalse(self.room.ready)
                self.assertTrue(self.act(remaining, net.READY))
                self.assertTrue(self.act(self.c, net.READY))
                self.assertEqual(self.room.phase, net.SELECT)


if __name__ == "__main__":
    main()
