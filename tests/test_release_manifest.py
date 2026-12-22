"""tools/release_manifest.py: python3 -m unittest discover -s tests -p 'test_release_manifest.py'"""
import hashlib, json, pathlib, subprocess, sys, tempfile, unittest

TOOL = pathlib.Path(__file__).resolve().parent.parent / "tools" / "release_manifest.py"


class ReleaseManifest(unittest.TestCase):
    def run_tool(self, d, version="1.2.0", date="2026-12-22"):
        return subprocess.run([sys.executable, str(TOOL), version, date, str(d)], capture_output=True, text=True)

    def test_files(self):
        with tempfile.TemporaryDirectory() as t:
            d = pathlib.Path(t)
            (d / "SW-AUDIO-1.2.0.dmg").write_bytes(b"mac")
            (d / "SW-AUDIO-1.2.0.exe").write_bytes(b"windows!")
            (d / "SW-AUDIO-1.2.0.tar.gz").write_bytes(b"linux")
            r = self.run_tool(d)
            self.assertEqual(r.returncode, 0, r.stderr)
            j = json.loads(r.stdout)
            self.assertEqual((j["version"], j["date"]), ("1.2.0", "2026-12-22"))
            self.assertEqual([(f["name"], f["platform"], f["size"]) for f in j["files"]],
                             [("SW-AUDIO-1.2.0.dmg", "macos", 3), ("SW-AUDIO-1.2.0.exe", "windows", 8), ("SW-AUDIO-1.2.0.tar.gz", "linux", 5)])
            self.assertEqual(j["files"][0]["sha256"], hashlib.sha256(b"mac").hexdigest())

    def test_refused(self):
        with tempfile.TemporaryDirectory() as t:
            d = pathlib.Path(t)
            self.assertNotEqual(self.run_tool(d).returncode, 0)            # nothing to publish
            (d / "a.dmg").write_bytes(b"x")
            self.assertNotEqual(self.run_tool(d, version="v1.2").returncode, 0)
            self.assertNotEqual(self.run_tool(d, date="22/12/2026").returncode, 0)
            (d / "empty.exe").write_bytes(b"")
            self.assertNotEqual(self.run_tool(d).returncode, 0)            # an empty file
            (d / "empty.exe").unlink()
            (d / "notes.txt").write_bytes(b"x")
            self.assertNotEqual(self.run_tool(d).returncode, 0)            # no platform
            (d / "notes.txt").unlink()
            (d / "bad name.dmg").write_bytes(b"x")
            self.assertNotEqual(self.run_tool(d).returncode, 0)


if __name__ == "__main__":
    unittest.main()
