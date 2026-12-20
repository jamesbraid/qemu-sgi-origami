#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Check scripts/sgi_model/re_drift.py against small RE repositories built
here."""

import io
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from sgi_model import re_drift

PAGE = "devices/foo/README.md"
V1 = "# Foo\n\n## Reset state\n\nold\n\n## Interrupts\n\nx\n"


def git(path, *args):
    subprocess.run(["git", "-C", str(path), "-c", "user.name=t",
                    "-c", "user.email=t@example.invalid",
                    "-c", "commit.gpgsign=false", *args],
                   check=True, capture_output=True)


def head(path):
    return subprocess.run(["git", "-C", str(path), "rev-parse", "HEAD"],
                          check=True, capture_output=True,
                          text=True).stdout.strip()


def commit(path, files):
    for name, text in files.items():
        f = path / name
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text(text)
    git(path, "add", "-A")
    git(path, "commit", "-q", "-m", "x")
    return head(path)


class DriftTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        tmp = pathlib.Path(self._tmp.name)
        self.clones = tmp / "clones"
        self.chips = self.clones / "chips"
        self.chips.mkdir(parents=True)
        git(self.chips, "init", "-q")
        self.pin = commit(self.chips, {PAGE: V1, "other.md": "# Other\n"})
        self.root = tmp / "qemu"
        self.pages = self.root / "docs/system/mips/sgi/hardware"
        self.pages.mkdir(parents=True)

    def cite(self, anchor="reset-state", path=PAGE, pin=None):
        return (f"Text.\n\n:re:`chips {path}#{anchor}\n"
                f"@{pin or self.pin[:12]}; inferred; software`\n")

    def page(self, name, body):
        (self.pages / f"{name}.rst").write_text(body)

    def scan(self):
        return re_drift.scan(self.root, self.clones)

    def test_slug_and_anchors(self):
        self.assertEqual(re_drift.slug("The `set-up` (0xff, x) *step*"),
                         "the-set-up-0xff-x-step")
        self.assertEqual(re_drift.slug("The _foo_ and __bar__ reg_x_y `a_b`"),
                         "the-foo-and-bar-reg_x_y-a_b")
        self.assertEqual(
            re_drift.anchors("# A\n```\n# no\n```\n## A\n<a id=\"x\"></a>\n"
                             "Setext\n======\n"),
            {"a", "a-1", "x", "setext"})

    def test_setext_title_is_a_plain_paragraph_only(self):
        self.assertEqual(
            re_drift.anchors("## Atx\n---\n- item\n---\n> quote\n---\n"
                             "\nPlain\n---\n"),
            {"atx", "plain"})

    def test_unchanged_pin_is_clean(self):
        self.page("foo", self.cite())
        stale, missing, skipped, bare, _ = self.scan()
        self.assertEqual((stale, missing, skipped, bare), ([], [], [], []))

    def test_changed_file_is_stale_but_not_an_unrelated_one(self):
        self.page("foo", self.cite())
        self.page("bar", self.cite(path="other.md", anchor="other"))
        commit(self.chips, {PAGE: V1.replace("old", "new")})
        stale, missing, _, _, _ = self.scan()
        self.assertEqual(missing, [])
        self.assertEqual(len(stale), 1)
        where, cite, pin, tip, n = stale[0]
        self.assertEqual((where, n, pin, tip),
                         ("docs/system/mips/sgi/hardware/foo.rst:3", 2,
                          self.pin, head(self.chips)))

    def test_missing_anchor_and_file(self):
        self.page("foo", self.cite() + self.cite(anchor="never") +
                  self.cite(path="other.md", anchor="other"))
        commit(self.chips, {PAGE: V1.replace("Reset state", "Reset")})
        git(self.chips, "rm", "-q", "other.md")
        git(self.chips, "commit", "-q", "-m", "rm")
        _, missing, _, _, _ = self.scan()
        self.assertEqual([m[2] for m in missing],
                         ["anchor removed since the pin",
                          "anchor not in the pinned file either",
                          "file missing at tip"])

    def test_unknown_pin_and_clone_are_skipped(self):
        self.page("foo", self.cite(pin="0" * 12))
        self.page("bar", self.cite().replace("chips", "crime"))
        _, _, skipped, _, _ = self.scan()
        self.assertEqual(sorted(w[0] for w in skipped),
                         ["docs/system/mips/sgi/hardware/bar.rst:3",
                          "docs/system/mips/sgi/hardware/foo.rst:3"])

    def test_pin_off_the_tip_history_is_skipped(self):
        main = subprocess.run(
            ["git", "-C", str(self.chips), "rev-parse", "--abbrev-ref",
             "HEAD"], check=True, capture_output=True, text=True).stdout.strip()
        git(self.chips, "checkout", "-q", "-b", "side")
        side = commit(self.chips, {PAGE: V1.replace("old", "side")})
        git(self.chips, "checkout", "-q", main)
        commit(self.chips, {PAGE: V1.replace("old", "new")})
        self.page("foo", self.cite(pin=side))
        stale, missing, skipped, _, _ = self.scan()
        self.assertEqual((stale, missing, len(skipped)), ([], [], 1))
        self.assertIn("not in the history", skipped[0][1])

    def test_pages_without_re_get_candidates_by_name(self):
        commit(self.chips, {"devices/foo/README.md": V1,
                            "devices/qux_dev/README.md": "# Q\n",
                            "platforms/ip99/README.md": "# P\n"})
        self.page("foo", "Nothing cited.\n")
        self.page("bar", "Models it. ``-device sgi-qux-dev`` is it.\n")
        self.page("none", "No match.\n")
        *_, bare, clones = self.scan()
        got = dict(re_drift.candidates(bare, clones))
        base = "docs/system/mips/sgi/hardware/"
        self.assertEqual(got[base + "foo.rst"], ["chips devices/foo"])
        self.assertEqual(got[base + "bar.rst"], ["chips devices/qux_dev"])
        self.assertEqual(got[base + "none.rst"], [])

    def test_check_exit_status(self):
        self.page("foo", self.cite(anchor="gone"))
        script = ROOT / "scripts/sgi_model/re_drift.py"
        argv = [sys.executable, str(script), str(self.clones),
                "--root", str(self.root)]
        plain = subprocess.run(argv, capture_output=True, text=True)
        checked = subprocess.run(argv + ["--check"], capture_output=True,
                                 text=True)
        self.assertEqual((plain.returncode, checked.returncode), (0, 1))
        self.assertIn("1 missing anchors or files", plain.stdout)
        out = io.StringIO()
        self.assertEqual(re_drift.report(self.root, self.clones, out), 1)


if __name__ == "__main__":
    unittest.main()
