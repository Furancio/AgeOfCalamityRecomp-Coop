import json, sys, tempfile, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from apply_patch import apply

class EditTests(unittest.TestCase):
    def test_edit_and_crlf_normalization(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); (root / "runtime").mkdir()
            (root / "runtime/a.c").write_bytes(b"one\r\ntwo\r\nthree\r\n")
            p = root / "edits.json"
            p.write_text(json.dumps({"format": 1, "files": {"runtime/a.c": [[4, 3, "TWO\nadded"]]}}))
            apply(p, root, {"runtime/a.c"})
            self.assertEqual((root / "runtime/a.c").read_bytes(), b"one\nTWO\nadded\nthree\n")
    def test_overlapping_edits_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); (root / "a.c").write_text("abcdef")
            p = root / "edits.json"; p.write_text(json.dumps({"format": 1, "files": {"a.c": [[1, 3, ""], [2, 2, ""]]}}))
            with self.assertRaises(ValueError): apply(p, root, {"a.c"})
            self.assertEqual((root / "a.c").read_text(), "abcdef")
    def test_unexpected_path_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); p = root / "bad.json"; p.write_text(json.dumps({"format": 1, "files": {"../outside": []}}))
            with self.assertRaises(ValueError): apply(p, root, {"runtime/allowed.c"})

if __name__ == "__main__": unittest.main()
