#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
# SPDX-License-Identifier: BSD-3-Clause
"""Work with the Visual Workstation access log (see io-trace.rst).

visws-io-trace.py convert LOG [-o OUT]     write pc-trace JSON lines
visws-io-trace.py summary LOG [--head N] [--skip K]   counts, then N records
visws-io-trace.py compare A B              how far two logs of one guest agree
"""

import argparse
import collections
import json
import sys

SCHEMA = "pc-trace/0"
# Registers whose value follows the clock, not the guest.
VOLATILE = {
    ("IOR", p)
    for p in (0x40, 0x41, 0x42, 0x43, 0x61, 0x71, 0x3FD, 0x1F7, 0x177, 0xF80)
} | {("MR", a) for a in (0xC2000038, 0xC6000010, 0xCA000000, 0xFEE00390)}
PORT_NAMES = [
    (0x20, 0x21, "8259 master"),
    (0xA0, 0xA1, "8259 slave"),
    (0x40, 0x43, "8254"),
    (0x60, 0x64, "keyboard"),
    (0x61, 0x61, "port 0x61"),
    (0x70, 0x73, "CMOS clock"),
    (0x80, 0x80, "diagnostic"),
    (0x92, 0x92, "A20"),
    (0x2E, 0x2F, "super I/O"),
    (0x3F8, 0x3FF, "COM1"),
    (0x2F8, 0x2FF, "COM2"),
    (0xCF8, 0xCF8, "PCI address"),
    (0xCF9, 0xCF9, "PIIX4 reset"),
    (0xCFC, 0xCFF, "PCI data"),
    (0xF80, 0xFBF, "PIIX4 PM"),
    (0xFC0, 0xFC9, "super I/O PM"),
    (0x1F0, 0x1F7, "IDE 0"),
    (0x170, 0x177, "IDE 1"),
    (0x4D0, 0x4D1, "8259 trigger"),
]


def port_name(port):
    return next((n for lo, hi, n in PORT_NAMES if lo <= port <= hi), "other")


def records(path):
    """Yield (taps, record) where a record is a dict; taps come from the '# tap' lines."""
    taps = []
    header = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("# tap "):
                _, _, space, base, size, name = line.split(None, 5)
                taps.append(
                    {
                        "space": space,
                        "base": base,
                        "size": size,
                        "name": name.strip(),
                    }
                )
                continue
            if line.startswith("# visws-io-trace"):
                header = dict(
                    x.split("=", 1) for x in line.split()[3:] if "=" in x
                )
                header["version"] = line.split()[2]
                continue
            if line.startswith("#") or not line.strip():
                continue
            try:
                ns, cpu, kind, addr, size, value, *extra = line.split()
                yield taps, header, {
                    "ns": int(ns),
                    "cpu": int(cpu),
                    "kind": kind,
                    "addr": int(addr, 16),
                    "size": int(size),
                    "value": int(value, 16),
                    "extra": extra,
                }
            except ValueError:
                return  # a run cut short ends in a partial line


def to_pc_trace(rec, n):
    k, extra = rec["kind"], rec["extra"]
    out = {"n": n, "ns": rec["ns"], "cpu": rec["cpu"]}
    if k in ("IOR", "IOW", "MR", "MW"):
        out.update(
            k="io",
            sp="port" if k.startswith("IO") else "mem",
            d="r" if k.endswith("R") else "w",
            pa=hex(rec["addr"]),
            w=rec["size"],
            v=hex(rec["value"]),
        )
        if extra:
            out["dev"] = extra[0]
        if any(x.startswith("err=") for x in extra):
            out["err"] = int(
                next(x for x in extra if x.startswith("err="))[4:]
            )
    elif k in ("IRQ+", "IRQ-"):
        out.update(
            k="irq",
            line=rec["addr"],
            lv=rec["value"],
            grp=extra[0] if extra else "",
        )
    elif k == "DLV":
        kv = dict(x.split("=", 1) for x in extra)
        out.update(
            k="dlv",
            pa=hex(rec["addr"]),
            v=hex(rec["value"]),
            dest=int(kv["dest"], 16),
            vec=int(kv["vec"], 16),
            mode=int(kv["mode"]),
        )
    elif k == "TSC":
        out.update(k="tsc", v=hex(rec["value"]))
    else:
        out.update(k="unknown", kind=k)
    return out


def convert(a):
    out = open(a.o, "w", encoding="utf-8") if a.o else sys.stdout
    n = 0
    first = True
    for taps, header, rec in records(a.log):
        if first:
            out.write(
                json.dumps(
                    {
                        "schema": SCHEMA,
                        "arch": "i386",
                        "source": "visws-io-trace/"
                        + header.get("version", "1"),
                        "machine": header.get("machine", ""),
                        "clock": "virtual ns (QEMU_CLOCK_VIRTUAL)",
                        "taps": taps,
                    }
                )
                + "\n"
            )
            first = False
        out.write(
            json.dumps(to_pc_trace(rec, n), separators=(",", ":")) + "\n"
        )
        n += 1
    out.write(json.dumps({"k": "end", "n": n, "stop": "eof"}) + "\n")
    if a.o:
        out.close()


def summary(a):
    kinds = collections.Counter()
    places = collections.Counter()
    head = []
    seen = 0
    for _, _, rec in records(a.log):
        kinds[rec["kind"]] += 1
        k = rec["kind"]
        if k in ("IOR", "IOW"):
            places[(k, "%#x" % rec["addr"], port_name(rec["addr"]))] += 1
        elif k in ("MR", "MW"):
            places[
                (
                    k,
                    "%#x" % rec["addr"],
                    rec["extra"][0] if rec["extra"] else "",
                )
            ] += 1
        elif k in ("IRQ+", "IRQ-"):
            places[(k, "%#x" % rec["addr"], rec["extra"][0])] += 1
        seen += k != "TSC"
        if len(head) < a.head and k != "TSC" and seen > a.skip:
            head.append(rec)
    print("records by kind:")
    for k, c in kinds.most_common():
        print(f"  {k:5} {c}")
    print(f"top {a.top} places:")
    for (k, addr, name), c in places.most_common(a.top):
        print(f"  {c:9} {k:5} {addr:12} {name}")
    print(f"first {len(head)} records:")
    for r in head:
        print(
            f"  {r['ns']:>14} cpu{r['cpu']:>2} {r['kind']:5} "
            f"{r['addr']:#012x} {r['size']} {r['value']:#x} "
            + " ".join(r["extra"])
        )


def normalised(path):
    """Yield (cpu, what the guest asked, ns).

    Time stamps are dropped, a clock register's value is not kept, and a run
    of reads of one such register is one record: how often a wait loop looped
    is not compared.
    """
    last = {}
    for _, _, r in records(path):
        if r["kind"] == "TSC":
            continue
        volatile = (r["kind"], r["addr"]) in VOLATILE
        what = (
            r["kind"],
            r["addr"],
            r["size"],
            None if volatile else r["value"],
            tuple(r["extra"]),
        )
        if volatile and last.get(r["cpu"]) == what:
            continue
        last[r["cpu"]] = what
        yield r["cpu"], what, r["ns"]


def compare(a):
    """Walk both logs together, keeping per-processor queues so memory stays small."""
    queues = {
        0: collections.defaultdict(collections.deque),
        1: collections.defaultdict(collections.deque),
    }
    total = [collections.Counter(), collections.Counter()]
    matched = collections.Counter()
    first = {}
    last_ns = [0, 0]
    sources = [normalised(a.a), normalised(a.b)]
    live = [True, True]

    def drain(cpu):
        qa, qb = queues[0][cpu], queues[1][cpu]
        while qa and qb:
            x, y = qa.popleft(), qb.popleft()
            if cpu not in first:
                if x == y:
                    matched[cpu] += 1
                else:
                    first[cpu] = (matched[cpu], x, y)

    while any(live):
        for side in (0, 1):
            if not live[side]:
                continue
            nxt = next(sources[side], None)
            if nxt is None:
                live[side] = False
                continue
            cpu, what, ns = nxt
            total[side][cpu] += 1
            last_ns[side] = ns
            queues[side][cpu].append(what)
            drain(cpu)
    print("cpu  records_a  records_b  common_prefix  first_difference")
    for cpu in sorted(set(total[0]) | set(total[1])):
        diff = ""
        if cpu in first:
            diff = f"#{first[cpu][0]}: {first[cpu][1]} vs {first[cpu][2]}"
        print(
            f"{cpu:3} {total[0][cpu]:10} {total[1][cpu]:10} {matched[cpu]:14}  {diff}"
        )
    print(f"last virtual time: {last_ns[0]} ns, {last_ns[1]} ns")


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("convert")
    c.add_argument("log")
    c.add_argument("-o")
    c.set_defaults(fn=convert)
    s = sub.add_parser("summary")
    s.add_argument("log")
    s.add_argument("--head", type=int, default=40)
    s.add_argument(
        "--skip",
        type=int,
        default=0,
        help="start the first-records list after this many records",
    )
    s.add_argument("--top", type=int, default=25)
    s.set_defaults(fn=summary)
    d = sub.add_parser("compare")
    d.add_argument("a")
    d.add_argument("b")
    d.set_defaults(fn=compare)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
