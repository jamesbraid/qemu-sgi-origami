# SPDX-License-Identifier: BSD-3-Clause

import importlib.util
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path

PATH = Path(__file__).parents[1] / "visws-io-trace.py"
spec = importlib.util.spec_from_file_location("visws_io_trace", PATH)
tool = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = tool
spec.loader.exec_module(tool)

LOG = """\
# visws-io-trace 1 machine=visws320
# fields: virtual-ns cpu kind addr size value [extra]
# tap port 0x0 0x10000 io
# tap mem 0xc2000000 0x1000 sgi-cobalt.cpu
100 -1 IRQ+ 0x18 0 0x1 cobalt
200 0 TSC 0x0 8 0x1234
200 0 IOW 0xcf8 4 0x80002000 io
210 0 IOR 0xcfc 4 0x71108086 io
220 0 MR 0xc2000038 4 0x77 sgi-cobalt.cpu
230 -1 DLV 0xfee00000 4 0x80d1 dest=0x0 vec=0xd1 mode=0
240 0 MR 0xe0000000 4 0xffffffff unclaimed err=3
250 0 MW 0xfee00
"""


class VisWSIOTrace(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.log = Path(self.dir.name) / "io.trc"
        self.log.write_text(LOG, encoding="utf-8")

    def tearDown(self):
        self.dir.cleanup()

    def converted(self):
        out = Path(self.dir.name) / "out.jsonl"
        a = tool.argparse.Namespace(log=str(self.log), o=str(out))
        tool.convert(a)
        return [json.loads(x) for x in out.read_text().splitlines()]

    def test_convert_matches_the_comparer_reader(self):
        recs = self.converted()
        # The comparer's reader wants the schema on line one and an end record.
        self.assertEqual(recs[0]["schema"], "pc-trace/0")
        self.assertEqual(recs[0]["arch"], "i386")
        self.assertEqual(len(recs[0]["taps"]), 2)
        self.assertEqual(recs[-1], {"k": "end", "n": 7, "stop": "eof"})
        io = recs[3]
        self.assertEqual(
            (io["k"], io["sp"], io["d"], io["pa"], io["w"], io["v"]),
            ("io", "port", "w", "0xcf8", 4, "0x80002000"),
        )
        self.assertEqual(recs[5]["dev"], "sgi-cobalt.cpu")

    def test_each_kind_converts(self):
        recs = self.converted()
        self.assertEqual(
            (recs[1]["k"], recs[1]["line"], recs[1]["lv"]), ("irq", 0x18, 1)
        )
        self.assertEqual((recs[2]["k"], recs[2]["v"]), ("tsc", "0x1234"))
        self.assertEqual(
            (recs[6]["k"], recs[6]["vec"], recs[6]["dest"]), ("dlv", 0xD1, 0)
        )
        self.assertEqual(recs[7]["err"], 3)

    def test_partial_last_line_is_dropped(self):
        self.assertEqual(self.converted()[-1]["n"], 7)

    def test_summary_counts(self):
        out = StringIO()
        with redirect_stdout(out):
            tool.summary(
                tool.argparse.Namespace(
                    log=str(self.log), head=2, skip=1, top=5
                )
            )
        text = out.getvalue()
        self.assertIn("IOR   1", text)
        self.assertIn("PCI address", text)
        # The first-records list starts after the skipped record, and drops TSC.
        self.assertNotIn("cpu-1 IRQ+", text)
        self.assertIn("cpu 0 IOW", text)

    def compare(self, text):
        other = Path(self.dir.name) / "b.trc"
        other.write_text(text)
        out = StringIO()
        with redirect_stdout(out):
            tool.compare(
                tool.argparse.Namespace(a=str(self.log), b=str(other))
            )
        return out.getvalue()

    def test_compare_ignores_volatile_values(self):
        # A clock register's value and every time stamp may differ.
        text = self.compare(
            LOG.replace("0x77", "0x99").replace("220 0", "221 0")
        )
        self.assertNotIn("#", text)
        self.assertIn("  0          4          4              4", text)

    def test_compare_finds_a_difference(self):
        text = self.compare(LOG.replace("0x71108086", "0x1"))
        self.assertIn("#1:", text)


if __name__ == "__main__":
    unittest.main()
