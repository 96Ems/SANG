#!/usr/bin/env python3
import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent))
from flipbook_extend_rg import extend_frame, extend_sheet


class ExtendRgTests(unittest.TestCase):
    def test_weighted_average_and_preservation(self):
        cell = 3
        raw = bytearray(cell * cell * 4)
        for i in range(cell * cell):
            raw[i * 4:i * 4 + 4] = bytes((10, 20, 7, 255))
        center = 4 * 4
        raw[center:center + 4] = bytes((99, 99, 9, 0))
        out, metrics = extend_frame(raw, cell, passes=1)
        self.assertEqual(out[center:center + 4], bytes((10, 20, 9, 0)))
        self.assertEqual(out[2::4], raw[2::4])
        self.assertEqual(out[3::4], raw[3::4])
        self.assertEqual(metrics["changed"], 1)

    def test_threshold_is_integer_alpha_below_26(self):
        cell = 2
        raw = bytearray(cell * cell * 4)
        for i in range(cell * cell):
            raw[i * 4:i * 4 + 4] = bytes((40, 50, 3, 26))
        raw[0:4] = bytes((200, 200, 4, 25))
        out, _ = extend_frame(raw, cell, passes=1)
        self.assertEqual(out[0:4], bytes((40, 50, 4, 25)))
        self.assertEqual(out[4:8], bytes((40, 50, 3, 26)))

    def test_confidence_weights_neighbours(self):
        cell = 3
        raw = bytearray(cell * cell * 4)
        center = 4 * 4
        left = 3 * 4
        right = 5 * 4
        raw[left:left + 4] = bytes((100, 100, 1, 255))
        raw[right:right + 4] = bytes((200, 200, 2, 128))
        out, _ = extend_frame(raw, cell, passes=1)
        expected = round((100.0 + 200.0 * 128.0 / 255.0) / (1.0 + 128.0 / 255.0))
        self.assertEqual(out[center], expected)
        self.assertEqual(out[center + 1], expected)
        self.assertEqual(out[center + 2], 0)
        self.assertEqual(out[center + 3], 0)

    def test_cells_are_independent(self):
        raw = bytearray(4 * 2 * 4)
        for y in range(2):
            for x in range(2):
                i = (y * 4 + x) * 4
                raw[i:i + 4] = bytes((10, 20, 1, 255))
        for y in range(2):
            for x in range(2, 4):
                i = (y * 4 + x) * 4
                raw[i:i + 4] = bytes((200, 201, 7, 0))
        out, metrics = extend_sheet(raw, 4, 2, 2, 2, 2, passes=1)
        self.assertEqual(out[8:16], raw[8:16])
        self.assertEqual(out[24:32], raw[24:32])
        self.assertEqual(metrics["changed"], 0)
        self.assertEqual(out[2::4], raw[2::4])
        self.assertEqual(out[3::4], raw[3::4])


if __name__ == "__main__":
    unittest.main()
