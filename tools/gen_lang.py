"""Regenerate the menu translation files from the built-in (English, Japanese) text pairs.

Every menu string in src/UI.cpp and src/TestScene.cpp is written as an English literal followed by
its Japanese literal (T("Enable", "有効にする"), Check("...", "...", id, ...), { "Off", "測らない" }).
This script collects those pairs and writes

  data/SKSE/Plugins/OStimAnchorAlign/lang/_template.json   English -> English, for translators
  data/SKSE/Plugins/OStimAnchorAlign/lang/japanese.json    English -> Japanese (built-in text)

Run it after changing menu text:  python tools/gen_lang.py
"""
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SOURCES = [ROOT / "src" / "UI.cpp", ROOT / "src" / "TestScene.cpp"]
OUT = ROOT / "data" / "SKSE" / "Plugins" / "OStimAnchorAlign" / "lang"

LIT = r'"((?:[^"\\\n]|\\.)*)"'
PAIR = re.compile(LIT + r"\s*,\s*" + LIT)


def unescape(s: str) -> str:
    return re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m.group(1), m.group(1)), s)


def pairs():
    seen = {}
    conflicts = set()
    for src in SOURCES:
        text = src.read_text(encoding="utf-8")
        for m in PAIR.finditer(text):
            en, ja = unescape(m.group(1)), unescape(m.group(2))
            if not en or not en.isascii() or ja.isascii():
                continue  # not an (English, Japanese) pair
            if en in seen and seen[en] != ja:
                conflicts.add(en)
                continue
            seen.setdefault(en, ja)
    return seen, conflicts


def write(path, obj):
    path.write_text(json.dumps(obj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def main():
    seen, conflicts = pairs()
    OUT.mkdir(parents=True, exist_ok=True)
    write(OUT / "_template.json", {
        "_comment": "Copy this file to <your language>.json in the same folder (any name not starting with '_'), "
                    "set \"language\" (shown in the menu) and \"gameLanguage\" (the game's sLanguage, e.g. GERMAN, "
                    "FRENCH, CHINESE, RUSSIAN; used by 'Auto'), then translate the right-hand side of \"strings\". "
                    "Missing or empty entries show the English text. Non-Latin scripts need the matching "
                    "Enable... option in SKSEMenuFramework.ini.",
        "language": "English (template)",
        "gameLanguage": "",
        "strings": {en: en for en in seen},
    })
    write(OUT / "japanese.json", {
        "_comment": "Built-in Japanese text. Edit to override it; entries removed here fall back to the built-in text.",
        "language": "日本語",
        "gameLanguage": "JAPANESE",
        "strings": {en: ja for en, ja in seen.items() if en not in conflicts},
    })
    print(f"{len(seen)} strings; {len(conflicts)} with context-dependent Japanese left to the built-in text: {sorted(conflicts)}")


if __name__ == "__main__":
    sys.exit(main())
