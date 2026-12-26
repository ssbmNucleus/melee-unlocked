"""Prevent incomplete or input-divergent recordings from passing the cross-play gate."""
import copy
from contextlib import redirect_stdout
import io
import unittest
from unittest.mock import patch

import slp_diff
from slp_diff import first_difference


class CoverageTests(unittest.TestCase):
    def setUp(self):
        self.a = {-123: {(0, 0): {"x": 1.0}, (1, 0): {"x": 2.0}},
                  -122: {(0, 0): {"x": 3.0}, (1, 0): {"x": 4.0}}}
        self.b = copy.deepcopy(self.a)

    def diff(self):
        return first_difference(self.a, self.b, ("x",))

    def test_equal(self):
        self.assertIsNone(self.diff())

    def test_truncated(self):
        del self.b[-122]
        self.assertEqual(self.diff(), (-122, None, ["missing frame in B"]))

    def test_extra_frame(self):
        self.b[-121] = copy.deepcopy(self.b[-122])
        self.assertIsNotNone(self.diff())

    def test_missing_player(self):
        del self.b[-122][(1, 0)]
        self.assertEqual(self.diff(), (-122, (1, 0), ["missing player in B"]))

    def test_extra_follower(self):
        self.b[-123][(0, 1)] = {"x": 1.0}
        self.assertIsNotNone(self.diff())

    def test_empty(self):
        self.assertIsNotNone(first_difference({}, {}, ("x",)))

    def test_missing_field(self):
        self.b[-123][(0, 0)] = {}
        self.assertIsNotNone(self.diff())

    def test_signed_zero(self):
        self.a[-123][(0, 0)]["x"] = 0.0
        self.b[-123][(0, 0)]["x"] = -0.0
        self.assertIsNotNone(self.diff())

    def test_changed_input(self):
        self.assertIsNotNone(first_difference({0: {(0, 0): {"buttons": 0}}},
                                             {0: {(0, 0): {"buttons": 256}}}, ("buttons",)))


class CommandLineTests(unittest.TestCase):
    def compare(self, post_a, post_b, pre_a, pre_b):
        output = io.StringIO()
        with patch("sys.argv", ["slp_diff.py", "a.slp", "b.slp", "--context", "0"]), \
             patch.object(slp_diff, "parse_slp",
                          side_effect=[(None, post_a, pre_a), (None, post_b, pre_b)]), \
             redirect_stdout(output):
            status = slp_diff.main()
        return status, output.getvalue()

    def test_input_only_divergence_still_fails_the_command(self):
        post = {-123: {(0, 0): dict.fromkeys(slp_diff.FIELDS, 0)}}
        pads = dict.fromkeys(slp_diff.INPUTS, 0)
        a = {-123: {(0, 0): pads}}
        b = {-123: {(0, 0): pads | {"buttons": 256}}}
        self.assertEqual(self.compare(post, post, a, a)[0], 0)
        status, output = self.compare(post, post, a, b)
        self.assertEqual(status, 1)
        self.assertIn("first input difference: frame -123 player (0, 0): buttons", output)
        self.assertIn("post-frame state identical", output)

    def test_context_identifies_changed_state_and_changed_inputs(self):
        base = dict.fromkeys(slp_diff.FIELDS, 0)
        post_a = {-123: {(0, 0): base}, -122: {(0, 0): base}}
        post_b = {-123: {(0, 0): base | {"state": 14}}, -122: {(0, 0): base}}
        pads = dict.fromkeys(slp_diff.INPUTS, 0)
        pre_a = {-123: {(0, 0): pads}, -122: {(0, 0): pads}}
        pre_b = {-123: {(0, 0): pads | {"buttons": 256}}, -122: {(0, 0): pads}}
        status, output = self.compare(post_a, post_b, pre_a, pre_b)
        self.assertEqual(status, 1)
        self.assertIn("first state difference: frame -123 player/follower (0, 0): state", output)
        self.assertIn("!!   -123", output)
        self.assertNotIn("!!   -122", output)
        self.assertEqual(output.count("inputs   A"), 1)
        self.assertIn("buttons 00000100", output)

    def test_empty_recording_on_either_side_is_rejected(self):
        post = {0: {(0, 0): dict.fromkeys(slp_diff.FIELDS, 0)}}
        for a, b in (({}, post), (post, {})):
            status, output = self.compare(a, b, {}, {})
            self.assertEqual(status, 1)
            self.assertIn("no post-frame events", output)


if __name__ == "__main__":
    unittest.main()
