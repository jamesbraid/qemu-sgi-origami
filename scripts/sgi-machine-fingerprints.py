#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Fingerprint every SGI machine an emulator builds, and compare two builds.

A fingerprint is a SHA-256 over the machine's QOM tree, walked from
/machine under -S -accel qtest after the machine is launched from the
emulator's own description alone (query-sgi-machines and check-sgi-machine):
one zeroed file per store and the default memory. Two builds with the same
fingerprints build the same machines, so a change that only moves data can be
shown to have changed none.

By default every standard size of every machine is captured with every
processor. --requests names a JSON file of others instead: check-sgi-machine's
arguments by the id each is reported under.

    sgi-machine-fingerprints.py capture QEMU OUT.json [--dump-dir DIR]
    sgi-machine-fingerprints.py compare OLD.json NEW.json

The dumps are the walked trees as text; diff two to see what a machine's
changed fingerprint is about.
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

UNRESERVED_RAM = ["-object",
                  "memory-backend-ram,id=sgi-ram,size=%dM,reserve=off",
                  "-machine", "memory-backend=sgi-ram"]


class Qmp:
    """A synchronous QMP session on a child's standard streams."""

    def __init__(self, argv):
        self.proc = subprocess.Popen(argv, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True,
                                     bufsize=1)
        self.counter = 0
        greeting = self.proc.stdout.readline()
        if not greeting:
            self.stderr = self.proc.stderr.read()
            self.proc.wait()
            raise RuntimeError(self.stderr.strip())
        self.call("qmp_capabilities")

    def send(self, command, arguments=None):
        self.counter += 1
        message = {"execute": command, "id": self.counter}
        if arguments:
            message["arguments"] = arguments
        return self.counter, json.dumps(message)

    def read_reply(self):
        while True:
            line = self.proc.stdout.readline()
            if not line:
                self.proc.wait()
                raise RuntimeError(self.proc.stderr.read().strip() or
                                   "QEMU closed QMP")
            reply = json.loads(line)
            if "id" in reply:
                return reply

    def call(self, command, arguments=None):
        _, text = self.send(command, arguments)
        self.proc.stdin.write(text + "\n")
        self.proc.stdin.flush()
        return self.read_reply()

    def pipeline(self, commands):
        """Run (command, arguments) pairs in one write; replies in order."""
        ids = []
        lines = []
        for command, arguments in commands:
            i, text = self.send(command, arguments)
            ids.append(i)
            lines.append(text)
        replies = {}
        # Write from a thread-free loop in blocks small enough that the
        # reply pipe cannot fill while QEMU waits on a full input pipe.
        block = 200
        for start in range(0, len(lines), block):
            chunk = ids[start:start + block]
            self.proc.stdin.write("\n".join(lines[start:start + block]) + "\n")
            self.proc.stdin.flush()
            for _ in chunk:
                reply = self.read_reply()
                replies[reply["id"]] = reply
        return [replies[i] for i in ids]

    def close(self):
        try:
            self.proc.stdin.write('{"execute":"quit"}\n')
            self.proc.stdin.flush()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()


def sha(text):
    return hashlib.sha256(text.encode()).hexdigest()


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"))


def standard_requests(q):
    """A request for each size and processor of each machine, by id."""
    return {
        f"{m['name']}.{size['smp']}.{size['nodes']}.{processor['id']}":
        {"machine": m["name"], "processor": processor["id"], **size}
        for m in q.call("query-sgi-machines")["return"]["machines"]
        for size in m["sizes"] for processor in m["processors"]}


def described(binary, requests):
    """(id, request, configuration) of each of @requests, or of each
    standard machine, whose sizes and processors may not all combine."""
    q = Qmp([binary, "-M", "none", "-nodefaults", "-display", "none", "-S",
             "-accel", "qtest", "-qmp", "stdio"])
    try:
        found = []
        for ident, request in (requests or standard_requests(q)).items():
            reply = q.call("check-sgi-machine", request)
            check = reply.get("return") or {
                "problems": [{"message": reply["error"]["desc"]}]}
            if "configuration" in check:
                found.append((ident, request, check["configuration"]))
            elif requests:
                raise SystemExit(f"{ident}: {check['problems'][0]['message']}")
        return found
    finally:
        q.close()


def machine_option(request):
    """The -M option that asks for @request."""
    options = [request["machine"]]

    def add(name, value):
        if isinstance(value, dict):
            value = value.items()
        elif isinstance(value, list):
            value = enumerate(value)
        else:
            options.append(f"{name}={value}")
            return
        for key, item in value:
            add(f"{name}.{key}", item)

    for name in ("nodes", "processor", "modules", "cables"):
        if name in request:
            add(name, request[name])
    if "population" in request:
        add("population", ":".join(map(str, request["population"])))
    return ",".join(options)


def normalise(text, directory):
    text = text.replace(directory, "<dir>")
    # QEMU puts a random number in the names it makes up.
    return re.sub(r"#(block|chr)\d+", r"#\1N", text)


def walk(q, directory, path="/machine"):
    """Every scalar and link property below @path, as sorted text lines."""
    listing = q.call("qom-list", {"path": path})
    if "error" in listing:
        return [f"{path}:!list"]
    lines = []
    names = []
    children = []
    for entry in listing["return"]:
        name, kind = entry["name"], entry["type"]
        if kind.startswith("child<"):
            children.append(name)
        else:
            names.append(name)
    replies = q.pipeline([("qom-get", {"path": path, "property": n})
                          for n in names])
    for name, reply in zip(names, replies):
        if "error" in reply:
            value = "!" + reply["error"]["class"]
        else:
            value = canonical(reply["return"])
        lines.append(normalise(f"{path}:{name}={value}", directory))
    for child in children:
        lines += walk(q, directory, f"{path}/{child}")
    return lines


def launch_arguments(binary, request, configuration, directory):
    """The command line of @request, its files made in @directory."""
    machine = machine_option(request)
    args = [binary]

    def make(name, size):
        path = os.path.join(directory, f"{name}.raw")
        with open(path, "wb") as f:
            f.truncate(size)
        return path

    for item in configuration["stores"]:
        name = item["name"]
        if "bind" in item:
            args += ["-global", f"{item['bind']['device']}."
                     f"{item['bind']['property']}={make(name, item['size'])}"]
            continue
        machine += f",{name}={name}"
        args += ["-blockdev",
                 f"driver=raw,node-name={name},file.driver=file,"
                 f"file.filename={make(name, item['size'])}" +
                 (",read-only=on" if item["read-only"] else "")]
    stored = any(s["initial"] == "boot-prom" for s in configuration["stores"])
    firmware = configuration["firmware"][0]
    if "property" in firmware:
        machine += f",{firmware['property']}={make('prom', firmware['size'])}"
    elif not stored:
        args += ["-bios", make("prom", firmware["size"])]
    for n in configuration["networks"]:
        if n["mac"].get("offset") == 0:
            machine += (f",{n['mac']['machine-property']}="
                        f"{n['mac']['default-address']}")
            break
    memory = (configuration["memory-per-node-mib"] *
              len(configuration["population"]))
    ram = (["-m", f"{memory}M"] if memory <= 16 * 1024 else
           [UNRESERVED_RAM[0], UNRESERVED_RAM[1] % memory,
            *UNRESERVED_RAM[2:]])
    return args + ["-M", machine,
                   "-smp", str(sum(configuration["population"])), *ram,
                   "-nodefaults", "-display", "none", "-S", "-accel", "qtest",
                   # The Indigo's clock shows the time it was started at.
                   "-rtc", "base=2000-01-01", "-qmp", "stdio"]


def fingerprint(job):
    binary, dump_dir, ident, request, configuration = job
    directory = tempfile.mkdtemp(prefix="sgi-fp-")
    try:
        q = Qmp(launch_arguments(binary, request, configuration, directory))
        try:
            text = "\n".join(sorted(walk(q, directory))) + "\n"
        finally:
            q.close()
    except RuntimeError as error:
        return ident, {"error": str(error)}
    finally:
        shutil.rmtree(directory, ignore_errors=True)
    if dump_dir:
        pathlib.Path(dump_dir, f"{ident}.txt").write_text(text)
    return ident, {"qom": sha(text)}


def capture(args):
    requests = (json.loads(args.requests.read_text())
                if args.requests else None)
    jobs = [(args.qemu, args.dump_dir, *found)
            for found in described(args.qemu, requests)
            if re.search(args.only, found[0])]
    results = {}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for ident, result in pool.map(fingerprint, jobs):
            results[ident] = result
            print(f"{ident}: {result.get('error') or result['qom'][:16]}",
                  file=sys.stderr)
    with open(args.out, "w") as f:
        json.dump(results, f, indent=1, sort_keys=True)
    return any("error" in result for result in results.values())


def compare(args):
    old, new = (json.loads(pathlib.Path(path).read_text())
                for path in (args.old, args.new))
    differ = [ident for ident in sorted(old | new)
              if ident not in old or ident not in new
              or "error" in old[ident] or old[ident] != new[ident]]
    print(f"{len(old | new) - len(differ)} machines match, "
          f"{len(differ)} differ")
    for ident in differ:
        print(f"  {ident}: " + (
            "only in the old build" if ident not in new else
            "only in the new build" if ident not in old else
            old[ident].get("error") or new[ident].get("error") or
            "another QOM tree"))
    return bool(differ)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="mode", required=True)
    c = sub.add_parser("capture")
    c.add_argument("qemu")
    c.add_argument("out")
    c.add_argument("--jobs", type=int, default=os.cpu_count())
    c.add_argument("--only", default="",
                   help="regular expression on the machine's id")
    c.add_argument("--requests", type=pathlib.Path,
                   help="JSON file of the machines to capture")
    c.add_argument("--dump-dir", help="also write each QOM dump here")
    k = sub.add_parser("compare")
    k.add_argument("old")
    k.add_argument("new")
    args = parser.parse_args()
    return capture(args) if args.mode == "capture" else compare(args)


if __name__ == "__main__":
    sys.exit(main())
