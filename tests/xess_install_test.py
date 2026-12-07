"""XeSS installation is atomic across downloads and preserves player-owned DLL sets."""
import hashlib
import io
import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from installer import steps


@unittest.skipUnless(os.name == 'nt', 'XeSS runtime installation is Windows only')
class XessInstall(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        self.ctx = SimpleNamespace(dest=root / 'game', temp=root / 'work',
                                   options=SimpleNamespace(xess=True), reporter=mock.Mock())
        self.payload = {name: ('pinned ' + name).encode() for name in
                        ('libxess.dll', 'libxess_fg.dll', 'libxell.dll', 'LICENSE.txt', 'third-party-programs.txt')}
        files = tuple((name, name, len(data), hashlib.sha256(data).hexdigest())
                      for name, data in self.payload.items())
        patch = mock.patch.object(steps, 'XESS_FILES', files)
        patch.start()
        self.addCleanup(patch.stop)
        self.open = mock.patch.object(steps.urllib.request, 'urlopen',
                                      side_effect=lambda url, **_: io.BytesIO(self.payload[url.rsplit('/', 1)[-1]]))

    def test_complete_bundle_and_licenses(self):
        with self.open:
            record = steps.Xess().run(self.ctx)
        self.assertEqual(record, {'installed': steps.XESS_VERSION})
        for name, content in self.payload.items():
            self.assertEqual((self.ctx.dest / 'xess' / name).read_bytes(), content)
        self.assertTrue(steps.Xess().current(self.ctx, record))
        (self.ctx.dest / 'xess/libxell.dll').unlink()
        self.assertFalse(steps.Xess().current(self.ctx, record))

    def test_bad_member_does_not_publish_a_partial_set(self):
        self.payload['libxess_fg.dll'] = b'corrupt download'
        with self.open:
            record = steps.Xess().run(self.ctx)
        self.assertEqual(record, {'failed': True})
        self.assertFalse((self.ctx.dest / 'xess/libxess.dll').exists())
        self.assertEqual(list(self.ctx.temp.rglob('*.part')), [])
        self.assertFalse(steps.Xess().current(self.ctx, record))

    def test_custom_version_is_preserved_without_mixing(self):
        folder = self.ctx.dest / 'xess'
        folder.mkdir(parents=True)
        (folder / 'libxess.dll').write_bytes(b'player SDK version')
        with self.open as download:
            self.assertEqual(steps.Xess().run(self.ctx), {'kept': True})
        download.assert_not_called()
        self.assertEqual(list(folder.iterdir()), [folder / 'libxess.dll'])

    def test_unselected_install_does_not_download(self):
        self.ctx.options.xess = False
        with self.open as download:
            self.assertEqual(steps.Xess().run(self.ctx), {})
        download.assert_not_called()


if __name__ == '__main__':
    unittest.main()
