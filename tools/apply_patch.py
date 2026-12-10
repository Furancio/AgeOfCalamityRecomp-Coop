"""Apply verified text edits without packaging original generated game source."""
import json
from pathlib import Path

def apply(edit_path: Path, root: Path, allowed: set[str]):
    document = json.loads(edit_path.read_text(encoding="utf-8"))
    if document.get("format") != 1 or set(document.get("files", {})) != allowed:
        raise ValueError("Edit manifest does not match the supported files")
    for name, edits in document["files"].items():
        if name not in allowed: raise ValueError(f"Unexpected edit target: {name}")
        path = root / name
        text = path.read_text(encoding="utf-8")
        previous = len(text) + 1
        for edit in reversed(edits):
            if not isinstance(edit, list) or len(edit) != 3: raise ValueError("Invalid edit")
            offset, length, insert = edit
            if not isinstance(offset, int) or not isinstance(length, int) or not isinstance(insert, str):
                raise ValueError("Invalid edit types")
            if offset < 0 or length < 0 or offset + length > len(text) or offset + length > previous:
                raise ValueError(f"Invalid or overlapping edit: {name}")
            text = text[:offset] + insert + text[offset + length:]
            previous = offset
        path.write_bytes(text.encode("utf-8"))
