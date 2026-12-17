"""Regression checks for Unreal shader discovery and streamed pak reads."""
import contextlib
import importlib.util
import io
import struct
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools/fuzz'))
from fuzz_shader_split import ss
import uepak


def archive(records):
    header = struct.pack('<5I', uepak.ARCHIVE_VERSION, 0, 0, 0, len(records))
    entries, payload = [], bytearray()
    for frequency, data in records:
        entries.append(struct.pack('<QIIB', len(payload), len(data), len(data), frequency))
        payload.extend(data)
    return header + b''.join(entries) + bytes(8) + payload


def sage(stage):
    code = bytes(0x80)
    ctl = bytearray(0xd8)
    ctl[:8] = ss.CTL_MAGIC + b'\xc9\0\0\0'
    struct.pack_into('<I', ctl, 0x44, len(code))
    ctl[0x56] = stage
    return b'Global/shader\0' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + ctl


class UnrealShaderRecords(unittest.TestCase):
    def test_ray_record_does_not_shift_following_indices(self):
        data = archive([(5, sage(5)), (7, sage(8)), (5, sage(5))])
        with contextlib.redirect_stdout(io.StringIO()) as log:
            rows = ss.ue_shaders(data, 'Global')
        self.assertEqual([(row[0], row[1]) for row in rows], [('Global#UE0', 'cs'), ('Global#UE2', 'cs')])
        self.assertIn('Global#UE1: unsupported NVN2 ray shader', log.getvalue())

    def test_mismatched_ray_frequency_is_rejected(self):
        with self.assertRaisesRegex(SystemExit, r'Global#UE0.*frequency 5'):
            ss.ue_shaders(archive([(5, sage(8))]), 'Global')

    def test_truncated_control_is_rejected(self):
        with self.assertRaisesRegex(SystemExit, r'Global#UE0.*NVN2 record'):
            ss.ue_shaders(archive([(7, sage(8)[:-1])]), 'Global')

    @unittest.skipUnless(importlib.util.find_spec('lz4'), 'LZ4 module is unavailable')
    def test_lz4_detection_accepts_a_valid_sage_record(self):
        import lz4.block

        record = sage(5)
        compressed = lz4.block.compress(record, store_size=False)
        header = struct.pack('<5I', uepak.ARCHIVE_VERSION, 0, 0, 0, 1)
        data = header + struct.pack('<QIIB', 0, len(compressed), len(record), 5) + bytes(8) + compressed
        decoded = uepak.lz4_shaders(data, uepak.archive(data))
        self.assertEqual(decoded, [record])
        expanded = uepak.decoded_archive(data, decoded)
        self.assertEqual(ss.ue_shaders(expanded, 'Global')[0][:2], ('Global#UE0', 'cs'))


class PakRangeReads(unittest.TestCase):
    def test_payload_reads_do_not_seek_to_end(self):
        class NoEndSeek(io.BytesIO):
            def seek(self, offset, whence=io.SEEK_SET):
                if whence == io.SEEK_END:
                    raise AssertionError('payload read sought to EOF')
                return super().seek(offset, whence)

        pak = uepak.Pak.__new__(uepak.Pak)
        pak.path, pak.length = 'fixture.pak', 8
        pak.f = NoEndSeek(b'12345678')
        self.assertEqual(pak.read_at(0, 4, False), b'1234')
        self.assertEqual(pak.read_at(4, 4, False), b'5678')
        with self.assertRaisesRegex(ValueError, 'do not lie inside'):
            pak.read_at(4, 5, False)
        pak.f.truncate(6)
        with self.assertRaisesRegex(ValueError, 'short read'):
            pak.read_at(4, 4, False)

    def test_backwards_range_reads_keep_cached_length(self):
        class TrackSeek(io.BytesIO):
            def __init__(self, data):
                super().__init__(data)
                self.seeks = []
            def seek(self, offset, whence=io.SEEK_SET):
                if whence == io.SEEK_END:
                    raise AssertionError('backwards read sought to EOF')
                self.seeks.append(offset)
                return super().seek(offset, whence)

        pak = uepak.Pak.__new__(uepak.Pak)
        pak.path, pak.length = 'backwards.pak', 16
        pak.f = TrackSeek(b'0123456789abcdef')
        self.assertEqual(pak.read_at(12, 4, False), b'cdef')
        self.assertEqual(pak.read_at(0, 4, False), b'0123')
        self.assertEqual(pak.read_at(8, 4, False), b'89ab')
        self.assertEqual(pak.f.seeks, [12, 0, 8])


class InlineSageRecordTable(unittest.TestCase):
    def test_inline_plain_and_zlib_sage_records(self):
        import zlib

        plain = sage(5)
        zbuf = zlib.compress(sage(5))
        blob = (
            b'HDR!'
            + struct.pack('<I', len(plain)) + plain
            + b'\x00\x00'
            + struct.pack('<I', len(zbuf)) + zbuf
        )
        out = []
        ss.ue_inline_shaders(blob, 'Inline', out)
        self.assertEqual([r[1] for r in out], ['cs', 'cs'])

    @unittest.skipUnless(importlib.util.find_spec('lz4'), 'LZ4 module is unavailable')
    def test_inline_lz4_sage_record_table_skips_ray_shader(self):
        import lz4.block

        entries = [(5, sage(5)), (7, sage(8)), (5, sage(5))]
        buf = bytearray(struct.pack('<I', len(entries)))
        for fr, rec in entries:
            comp = lz4.block.compress(rec, store_size=False)
            buf += struct.pack('<I', len(comp)) + comp + struct.pack('<IB', len(rec), fr)
        out = []
        with contextlib.redirect_stdout(io.StringIO()) as log:
            ss.ue_inline_shaders(bytes(buf), 'InlineTable', out)
        self.assertEqual([r[1] for r in out], ['cs', 'cs'])
        self.assertIn('unsupported NVN2 ray shader', log.getvalue())
