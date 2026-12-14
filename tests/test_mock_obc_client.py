import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "tools"))
import mock_obc_client as obc  # noqa: E402


class MockObcClientTests(unittest.TestCase):
    def test_build_app_info(self):
        pkt = obc.build_app_info("mywhoosh", "5.7.0")
        self.assertEqual(pkt[0], obc.MSG_APP_INFO)
        self.assertEqual(pkt[1], 0x01)
        id_len = pkt[2]
        self.assertEqual(pkt[3 : 3 + id_len], b"mywhoosh")
        ver_pos = 3 + id_len
        ver_len = pkt[ver_pos]
        self.assertEqual(pkt[ver_pos + 1 : ver_pos + 1 + ver_len], b"5.7.0")
        cnt_pos = ver_pos + 1 + ver_len
        self.assertEqual(pkt[cnt_pos], len(obc.MYWHOOSH_SUPPORTED))
        self.assertEqual(list(pkt[cnt_pos + 1 :]), obc.MYWHOOSH_SUPPORTED)

    def test_consume_single_button_frame(self):
        buf = bytearray([0x01, 0x01, 0x01])
        pairs = obc.consume_obc_buttons(buf)
        self.assertEqual(pairs, [(0x01, 1)])
        self.assertEqual(buf, bytearray())

    def test_consume_multi_pair_single_frame(self):
        buf = bytearray([0x01, 0x01, 0x01, 0x18, 0x00])
        pairs = obc.consume_obc_buttons(buf)
        self.assertEqual(pairs, [(0x01, 1), (0x18, 0)])
        self.assertEqual(buf, bytearray())

    def test_coalesced_button_and_button_frames(self):
        buf = bytearray([0x01, 0x01, 0x01, 0x01, 0x01, 0x00])
        p1 = obc.consume_obc_buttons(buf)
        self.assertEqual(p1, [(0x01, 1)])
        self.assertEqual(buf, bytearray([0x01, 0x01, 0x00]))
        p2 = obc.consume_obc_buttons(buf)
        self.assertEqual(p2, [(0x01, 0)])
        self.assertEqual(buf, bytearray())

    def test_coalesced_button_and_status_frame(self):
        buf = bytearray([0x01, 0x02, 0x01, 0x02, 90, 0x01])
        pairs = obc.consume_obc_buttons(buf)
        self.assertEqual(pairs, [(0x02, 1)])
        self.assertEqual(buf, bytearray([0x02, 90, 0x01]))

    def test_partial_frame_stops_cleanly(self):
        buf = bytearray([0x01, 0x01, 0x01, 0x02])
        pairs = obc.consume_obc_buttons(buf)
        self.assertEqual(pairs, [(0x01, 1)])
        self.assertEqual(buf, bytearray([0x02]))


if __name__ == "__main__":
    unittest.main()
