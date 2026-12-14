"""Synthetic binary APK fixtures. Run with python3 tools/labels/test_labels.py."""
from pathlib import Path
import hashlib
import struct
import subprocess
import tempfile
import unittest
import zipfile

HERE = Path(__file__).resolve().parent
U = 0xffffffff
RID = 0x7f010005
NS = 'http://schemas.android.com/apk/res/android'


def pack(fmt, *args):
    return struct.pack('<' + fmt, *args)


def padded(data):
    return data + b'\0' * (-len(data) % 4)


def chunk(kind, header=b'', payload=b''):
    return pack('HHI', kind, 8 + len(header), 8 + len(header) + len(payload)) + header + payload


def pool(strings, utf8=True):
    offsets, data = b'', b''
    for s in strings:
        offsets += pack('I', len(data))
        chars = s.encode('utf-16le')
        if utf8:
            raw = s.encode('utf-8')
            data += pack('BB', len(chars)//2, len(raw)) + raw + b'\0'
        else:
            data += pack('H', len(chars)//2) + chars + b'\0\0'
    return chunk(1, pack('5I', len(strings), 0, 256 if utf8 else 0, 28 + len(offsets), 0),
                 offsets + padded(data))


def manifest(kind=1, value=RID, text='', ns=3):
    strings = ['manifest', 'application', 'label', NS, text]
    header = pack('II', 1, U)

    def start(index, attrs=b''):
        return chunk(0x102, header, pack('II6H', U, index, 20, 20, len(attrs)//20, 0, 0, 0) + attrs)

    def end(index):
        return chunk(0x103, header, pack('II', U, index))

    attr = pack('IIIHBBI', ns, 2, U, 8, 0, kind, value)
    return chunk(3, payload=pool(strings) + start(0) + start(1, attr) + end(1) + end(0))


def table(items):
    # Each item is (four locale bytes, string, entry-offset encoding, compact?).
    types = b''
    for i, (lang, label, flags, compact) in enumerate(items):
        config = bytearray(64)
        config[:4] = pack('I', 64)
        config[8:12] = lang
        if flags == 1:
            offsets, count = pack('HH', 5, 0), 1
        elif flags == 2:
            offsets, count = pack('6H', *([65535]*5 + [0])), 6
        else:
            offsets, count = pack('6I', *([U]*5 + [0])), 6
        header = pack('BBHII', 1, flags, 0, count, 20 + len(config) + len(offsets)) + config
        entry = pack('HHI', 0, 8 | (3 << 8), i) if compact else pack('HHIHBBI', 8, 0, 0, 8, 0, 3, i)
        types += chunk(0x201, header, offsets + entry)
    package = chunk(0x200, pack('I', 0x7f) + bytes(276), types)
    return chunk(2, pack('I', 1), pool([v[1] for v in items], False) + package)


class TestLabels(unittest.TestCase):
    def test_stream(self):
        with tempfile.TemporaryDirectory(dir=HERE) as d:
            work = Path(d)
            subprocess.run(['javac', '--release', '8', '-Xlint:-options', '-d', d,
                            str(HERE/'AppLabels.java')], check=True)

            def archive(name, xml=None, resources=None):
                f = work / name
                f.parent.mkdir(exist_ok=True)
                with zipfile.ZipFile(f, 'w', zipfile.ZIP_DEFLATED) as z:
                    if xml is not None:
                        z.writestr('AndroidManifest.xml', xml)
                    if resources is not None:
                        z.writestr('resources.arsc', resources)
                return f

            def record(f, pkg):
                return f'package:{f}={pkg}'

            default = (bytes(4), 'Default', 0, False)
            generic = (b'zh\0\0', '中文', 2, True)
            cn = (b'zhCN', '简体', 1, False)
            literal = archive('dir==/base.apk', manifest(3, 4, ' A\tB\nC\u202eD '))
            zh = archive('zh.apk', manifest(), table([default, generic, cn]))
            base = archive('with-split/base.apk', manifest(), table([default]))
            archive('with-split/split_config.zh.apk', resources=table([generic]))
            isolated = archive('bad-split/base.apk', manifest(), table([default]))
            (isolated.parent/'split_config.zh.apk').write_bytes(b'bad')
            archive('bad-split/split_other.apk', resources=table([cn]))
            malformed = archive('truncated.apk', manifest()[:-1])
            missing = archive('no-table.apk', manifest())
            other = archive('not-android.apk', manifest(3, 4, 'Wrong', ns=U))
            wrong = archive('wrong-id.apk', manifest(1, RID+1), table([default, cn]))
            huge = archive('large.apk', b'0' * (2*1024*1024 + 1))
            # A large game-like APK: sparse gap before its central directory, no large allocation.
            raw = literal.read_bytes()
            central = struct.unpack_from('<I', raw, len(raw)-6)[0]
            shifted = 0x80000100
            large = work/'sparse.apk'
            with large.open('wb') as fp:
                fp.write(raw[:central]); fp.seek(shifted)
                fp.write(raw[central:-6] + pack('I', shifted) + raw[-2:])
            rows = [record(large, 'large.game'), record(malformed, 'bad.xml'), record(missing, 'bad.resources'),
                    record(work/'absent.apk', 'absent'), record(other, 'bad.namespace'),
                    record(wrong, 'bad.entry'), record(literal, 'invalid pkg'), record(huge, 'bad.large'),
                    'package:/' + 'A'*9000 + '=long', record(literal, 'literal'), record(zh, 'zh.cn'),
                    record(base, 'zh.split'), record(isolated, 'plain')]
            result = subprocess.run(['java', '-cp', d, 'AppLabels'], input='\r\n'.join(rows),
                                    text=True, capture_output=True, check=True)
            self.assertEqual(result.stdout, 'large.game\tA B C D\nliteral\tA B C D\nzh.cn\t简体\nzh.split\t中文\nplain\tDefault\n.\n')
            self.assertEqual(result.stderr, '')
            # The desktop JVM has no framework. Even in --system mode it must
            # still read APKs, reject invalid names and report the right source.
            system = subprocess.run(['java', '-cp', d, 'AppLabels', '--system', '0'],
                                    input=record(zh, 'example.maps')+'\npackage:unknown.path\n',
                                    text=True, capture_output=True, check=True)
            self.assertEqual(system.stdout, 'example.maps\t简体\n#counts\t0\t1\n.\n')

    def test_artifact(self):
        with zipfile.ZipFile(HERE/'../../module/bin/app-labels.jar') as jar:
            self.assertEqual(jar.namelist(), ['classes.dex'])
            dex = jar.read('classes.dex')
            self.assertTrue(dex.startswith(b'dex\n'))
            self.assertEqual(dex[12:32], hashlib.sha1(dex[32:]).digest())
            self.assertIn(b'LAppLabels;', dex)
            self.assertIn(b'LAppLabels$SystemLabels;', dex)
            self.assertIn(b'getApplicationLabel', dex)
            self.assertIn(b'queryIntentActivities', dex)


if __name__ == '__main__':
    unittest.main()
