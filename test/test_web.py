#!/usr/bin/env python3
"""Checks the texts of the web app: python3 test/test_web.py"""

import json
import re
import unittest
from pathlib import Path

WEB = Path(__file__).resolve().parent.parent / "web"


class Texts(unittest.TestCase):
    def setUp(self):
        self.texts = {file.stem: json.loads(file.read_text("utf-8")) for file in (WEB / "locales").glob("*.json")}

    def test_languages(self):
        self.assertEqual(set(self.texts), {"en", "es", "fr", "it"})
        for language, translated in self.texts.items():
            self.assertEqual(set(translated), set(self.texts["en"]), language)
            for key, text in translated.items():
                self.assertEqual(key.count("%@"), text.count("%@"), (language, key))

    def test_all_translated(self):
        for file in (WEB / "js").rglob("*.js"):
            for key in re.findall(r"\bt\('((?:[^'\\]|\\.)*)'", file.read_text("utf-8")):
                self.assertIn(key.replace("\\n", "\n"), self.texts["en"], file.name)


if __name__ == "__main__":
    unittest.main()
