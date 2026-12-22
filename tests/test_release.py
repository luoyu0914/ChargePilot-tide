"""Offline release gates and upgrade checks, no Android commands or real module paths."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from release import channel, strip_pilot, validate


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / 'bin').mkdir()
        (self.root / 'webroot').mkdir()

    def metadata(self, tag, pilot=False, suffix='', feed='update.json'):
        version = tag[1:]
        (self.root / 'module.prop').write_text(
            f'version={tag}\nversionCode=148\nupdateJson=https://example.invalid/{feed}\n'
            + ('wiredPilot=1\n' if pilot else ''))
        (self.root / 'webroot/app.js').write_text(f'const UI_VERSION = "{version}";')
        (self.root / 'bin/charged').write_bytes(f'ChargePilot-tide {version}{suffix}\0'.encode()
                                                + (b'tide.request' if pilot else b''))

    def test_tags(self):
        self.assertEqual(channel('v1.5.0'), 'stable')
        self.assertEqual(channel('v1.6.0-rc.11'), 'rc')
        self.assertEqual(channel('v1.6.0-beta.1'), 'beta')
        for tag in ('v1', 'v1.5.0-rc', 'v1.5.0-dev.1', 'v1.5.0-rc.1-extra', 'v1.5.0\n'):
            with self.assertRaises(ValueError):
                channel(tag)

    def test_channel_boundary(self):
        for tag, feed in [('v1.5.0', 'update.json'), ('v1.6.0-rc.1', 'update-beta.json')]:
            self.metadata(tag, feed=feed)
            self.assertFalse(validate(tag, self.root))
            self.metadata(tag, True, ' [wired-pilot]', feed)
            with self.assertRaises(ValueError):
                validate(tag, self.root)
        tag = 'v1.6.0-beta.1'
        self.metadata(tag, True, ' [wired-pilot]', 'update-beta.json')
        self.assertTrue(validate(tag, self.root))
        self.metadata(tag, True, ' [test]', 'update-beta.json')
        with self.assertRaises(ValueError):
            validate(tag, self.root)
        self.metadata(tag)
        with self.assertRaises(ValueError):
            validate(tag, self.root)

    def test_version_mismatch(self):
        self.metadata('v1.5.0')
        with self.assertRaises(ValueError):
            validate('v1.5.1', self.root)
        (self.root / 'webroot/app.js').write_text('const UI_VERSION = "1.4.0";')
        with self.assertRaises(ValueError):
            validate('v1.5.0', self.root)

    def test_unmarked_or_partial_controls(self):
        path = self.root / 'webroot/app.js'
        for content in ('tide.request', '// WIRED_PILOT_BEGIN\n', '// WIRED_PILOT_END\n'):
            path.write_text(content)
            with self.assertRaises(ValueError):
                strip_pilot(path)

    def test_upgrade(self):
        self.metadata('v1.5.0')
        old = self.root / 'old'
        (old / 'runtime/samples').mkdir(parents=True)
        keep = ('config.conf', 'games.list', 'app-rules.conf', 'runtime/cloud-apps.tsv',
                'runtime/samples/current.csv', 'runtime/samples/part.csv.zst')
        skip = ('runtime/tide.request', 'runtime/tide.adaptive', 'runtime/charged.pid')
        for name in keep + skip:
            (old / name).write_text(name)
        installer = self.root / 'customize.sh'
        installer.write_text(Path('module/customize.sh').read_text())
        strip_pilot(installer)
        script = installer.read_text()
        target = 'OLD_MOD="/data/adb/modules/charge_pilot"'
        self.assertEqual(script.count(target), 1)
        prelude = '''MODPATH=$1
abort(){ exit 77; }
ui_print(){ :; }
getprop(){ :; }
set_perm_recursive(){ :; }
set_perm(){ :; }
'''
        subprocess.run(['sh', '-c', prelude + script.replace(target, 'OLD_MOD=$2'),
                        'test', self.root, old], check=True)
        for name in keep:
            self.assertEqual((self.root / name).read_text(), name)
        for name in skip:
            self.assertFalse((self.root / name).exists())


if __name__ == '__main__':
    unittest.main()
