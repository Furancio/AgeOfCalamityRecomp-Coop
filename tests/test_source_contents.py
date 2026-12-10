import json, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

class SourceContentsTests(unittest.TestCase):
    def test_generated_game_files_are_only_referenced_as_insertions(self):
        edits = json.loads((ROOT / "patches/edits.json").read_text(encoding="utf-8"))["files"]
        generated = {p: changes for p, changes in edits.items() if p.startswith("build/win/generated/")}
        self.assertTrue(generated)
        self.assertTrue(all(length == 0 for changes in generated.values() for _, length, _ in changes))
        self.assertTrue(all("coop_" in inserted for changes in generated.values() for _, _, inserted in changes))
    def test_packaged_source_has_no_game_files_or_executables(self):
        banned = {".exe", ".dll", ".bin", ".nsp", ".nca", ".nso", ".a", ".o"}
        for folder in ("mod", "patches", "tools"):
            for path in (ROOT / folder).rglob("*"):
                if path.is_file() and "__pycache__" not in path.parts:
                    self.assertNotIn(path.suffix.lower(), banned, str(path))

if __name__ == "__main__": unittest.main()
