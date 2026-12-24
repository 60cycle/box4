#!/usr/bin/env python3
"""Runs fw4bench (plugin/test/bench.cpp) several times and reports the median and the spread of what it measures.

  tools/bench.py render [DIR] [--update]         the fixed renders against plugin/test/renders.sha256
  tools/bench.py run [DIR] [-n 7]                one build
  tools/bench.py ab DIR_A DIR_B [-n 7]           two builds by turns (A B, B A, A B ...), and the difference
  tools/bench.py show FILE [FILE]                a saved result, or two side by side
  tools/bench.py sizes BUILD_DIR                 what the binaries weigh and how long the VST3 takes to load

DIR is a folder with fw4bench and libfw4bench.so (default plugin/build-perf/bench). Copy it to keep a build for a
later comparison. The hashes of every run are compared with the reference: a run that plays anything else fails.
Linux only.

The runs do the same work to the instruction, so what differs between them is what else the computer was doing.
Two things are done about that:
- Every run is tied to one processor (--cpu, default: the least busy core), and unless --no-guard is given a
  program that only waits is tied to the core's other hardware thread, so that the scheduler puts nothing else
  there. A program working on that thread makes the benchmark a third slower; with the guard the core is always
  shared in the same way, which costs a constant fifth against a core that is otherwise idle.
- Besides the median, least and most of the runs, the report has every block's own least ("quiet") and median
  ("typical") over the runs, summed. Cycles do not depend on the clock rate, which follows the load of the other
  cores: the quiet cycles are the steadiest number here.
"""

import argparse
import array
import json
import os
import resource
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_DIR = os.path.join(ROOT, "plugin", "build-perf", "bench")
REFERENCE = os.path.join(ROOT, "plugin", "test", "renders.sha256")
CLASSES = ["steady", "fresh", "load", "knobs", "presets", "pedal", "switch"]
UNITS = ["dl4", "mm4", "fm4"]


def read_reference():
    ref = {}
    if os.path.exists(REFERENCE):
        for line in open(REFERENCE):
            parts = line.split()
            if len(parts) == 2 and not line.startswith("#"):
                ref[parts[0]] = parts[1]
    return ref


def check_hashes(hashes, ref, where):
    """False if anything that plays, or that the pedal shows or keeps, differs from the reference. The clocks of
    the emulated processors (names ending in -clocks) move with the JIT's block layout: a difference there is
    said, and is not a failure."""
    bad = [name for name, h in hashes.items() if ref.get(name) != h]
    for name in bad:
        if name.endswith("-clocks"):
            print("note: %s differ from the reference (%s): the emulation stopped at another instruction" % (name, where), file=sys.stderr)
        else:
            print("HASH MISMATCH %s: %s, reference %s (%s)" % (name, hashes[name], ref.get(name, "none"), where), file=sys.stderr)
    return not [name for name in bad if not name.endswith("-clocks")]


def cpu_busy(seconds):
    def snap():
        d = {}
        for line in open("/proc/stat"):
            p = line.split()
            if p[0].startswith("cpu") and p[0][3:].isdigit():
                v = list(map(int, p[1:9]))
                d[int(p[0][3:])] = (sum(v), v[3] + v[4])
        return d
    a = snap()
    time.sleep(seconds)
    b = snap()
    return {c: 1.0 - (b[c][1] - a[c][1]) / max(1, b[c][0] - a[c][0]) for c in a}


def thread_siblings(cpu):
    """The hardware threads of the core that cpu belongs to."""
    try:
        text = open("/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list" % cpu).read().strip()
    except OSError:
        return [cpu]
    threads = []
    for part in text.split(","):
        lo, _, hi = part.partition("-")
        threads += range(int(lo), int(hi or lo) + 1)
    return threads


class Guard:
    """fw4bench guard on the other threads of the benchmark's core, for as long as the runs take."""

    def __init__(self, bench_dir, cpu, enabled):
        self.procs = []
        self.cpus = [t for t in thread_siblings(cpu) if t != cpu] if enabled else []
        for t in self.cpus:
            self.procs.append(subprocess.Popen(["taskset", "-c", str(t), os.path.join(bench_dir, "fw4bench"), "guard"],
                                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        if self.procs:
            time.sleep(0.3)
            if any(p.poll() is not None for p in self.procs):
                self.stop()
                sys.exit("%s has no guard mode: build it again, or pass --no-guard" % os.path.join(bench_dir, "fw4bench"))

    def stop(self):
        for p in self.procs:
            p.kill()
            p.wait()
        self.procs = []

    def __str__(self):
        return "guard on cpu %s" % ",".join(map(str, self.cpus)) if self.cpus else "no guard"


def pick_cpu(arg):
    """The processor to run on: the one asked for, or the first thread of the core that does the least."""
    if arg not in (None, "auto"):
        return int(arg)
    allowed = os.sched_getaffinity(0)
    busy = cpu_busy(1.0)
    best = None
    for cpu in sorted(allowed):
        threads = thread_siblings(cpu)
        if cpu != min(threads):
            continue
        load = sum(busy.get(t, 0.0) for t in threads) + (0.05 if cpu == 0 else 0.0)  # cpu 0 takes most interrupts
        if best is None or load < best[0]:
            best = (load, cpu)
    return best[1]


def run_once(bench_dir, cpu):
    """One run of fw4bench: its numbers, reduced to one value per metric."""
    exe = os.path.join(bench_dir, "fw4bench")
    tmp = tempfile.mkdtemp(prefix="fw4bench-")
    try:
        js, blk = os.path.join(tmp, "run.json"), os.path.join(tmp, "run.blocks")
        cmd = ["taskset", "-c", str(cpu), exe, "bench", "--json", js, "--blocks", blk]
        r0 = resource.getrusage(resource.RUSAGE_CHILDREN)
        t0 = time.monotonic()
        p = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        wall = time.monotonic() - t0
        r1 = resource.getrusage(resource.RUSAGE_CHILDREN)
        if p.returncode != 0:
            sys.exit("fw4bench failed (%d): %s" % (p.returncode, p.stderr.decode(errors="replace")[-2000:]))
        data = json.load(open(js))
        pairs = array.array("I")
        with open(blk, "rb") as f:
            pairs.frombytes(f.read())
        blocks, block_cycles = pairs[0::2], pairs[1::2]  # ns and cycles of every block
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    rate = data["rate"]
    seg = data["segments"]
    m = {}

    def total(key, pred=lambda s: True):
        return sum(s[key] for s in seg if pred(s))

    def per_second(key, pred, scale):
        samples = total("samples", pred)
        return total(key, pred) * scale / (samples / rate) if samples else 0.0

    everything = lambda s: True
    m["audio_s"] = total("samples") / rate
    # CPU time of the audio thread, in ms for each second of audio (10 = 1 % of one core)
    m["cpu_ms_per_s"] = per_second("cpu_ns", everything, 1e-6)
    for c in CLASSES:
        m["cpu_ms_per_s." + c] = per_second("cpu_ns", lambda s, c=c: s["class"] == c, 1e-6)
    for u in UNITS:
        if any(s["unit"] == u for s in seg):
            m["cpu_ms_per_s." + u] = per_second("cpu_ns", lambda s, u=u: s["unit"] == u, 1e-6)
    # the block that took longest, and the one that only one block in a thousand takes longer than
    m["worst_block_us"] = max(s["max_ns"] for s in seg) / 1e3
    for c in CLASSES:
        worst = [s["max_ns"] for s in seg if s["class"] == c]
        if worst:
            m["worst_block_us." + c] = max(worst) / 1e3
    ordered = sorted(blocks)
    m["block_p999_us"] = ordered[min(len(ordered) - 1, int(len(ordered) * 0.999))] / 1e3
    m["block_median_us"] = ordered[len(ordered) // 2] / 1e3
    if data.get("counters"):
        m["cycles_M_per_s"] = per_second("cycles", everything, 1e-6)
        m["instr_M_per_s"] = per_second("instructions", everything, 1e-6)
        m["instr_M_per_s.steady"] = per_second("instructions", lambda s: s["class"] == "steady", 1e-6)
        m["ipc"] = total("instructions") / max(1, total("cycles"))
    # memory taken on the audio thread, inside processBlock
    m["allocs_per_s"] = per_second("allocs", everything, 1.0)
    m["alloc_kb_per_s"] = per_second("alloc_bytes", everything, 1.0 / 1024)
    for c in CLASSES:
        m["allocs_per_s." + c] = per_second("allocs", lambda s, c=c: s["class"] == c, 1.0)
    for key, value in data["memory"].items():
        m["mem." + key] = value
    # from a new instance (or a state given to one, or another unit asked for) to a unit that plays
    for kind in ("new", "state", "switch"):
        loads = [l for l in data["loads"] if l["kind"] == kind]
        if loads:
            m["load_%s_wall_ms" % kind] = statistics.mean(l["wall_ms"] for l in loads)
            m["load_%s_cpu_ms" % kind] = statistics.mean(l["cpu_ms"] for l in loads)
    m["run_wall_s"] = wall
    m["run_cpu_s"] = (r1.ru_utime + r1.ru_stime) - (r0.ru_utime + r0.ru_stime)
    ranges = [(x["unit"], x["class"], x["blocks"], x["samples"]) for x in seg]
    loads = [(l["kind"], l["cpu_ms"]) for l in data["loads"]]
    return {"metrics": m, "hashes": data["hashes"], "blocks": blocks, "block_cycles": block_cycles if data.get("counters") else None,
            "ranges": ranges, "loads": loads, "rate": rate}


def aggregate(runs):
    """Median, least and most of every metric over the runs. Then the same audio block by block: other programs
    disturb a run for seconds at a time, so the least a block took in any run is what it costs when nothing is in
    the way ("quiet"), and the median what it mostly costs ("typical")."""
    agg = {}
    for key in runs[0]["metrics"]:
        v = [r["metrics"][key] for r in runs if key in r["metrics"]]
        agg[key] = {"median": statistics.median(v), "min": min(v), "max": max(v), "values": v}

    def single(key, value):
        agg[key] = {"median": value, "min": value, "max": value, "values": [value]}

    if len({len(r["blocks"]) for r in runs}) == 1 and len({tuple(r["ranges"]) for r in runs}) == 1:
        series = [("ms", "blocks", 1e-6, 1e-3)]
        if all(r["block_cycles"] is not None for r in runs):
            series.append(("Mcycles", "block_cycles", 1e-6, 1e-3))
        for what, field, scale, block_scale in series:
            columns = list(zip(*(r[field] for r in runs)))
            for name, per_block in (("quiet", [min(c) for c in columns]), ("typical", [statistics.median(c) for c in columns])):
                amount, samples, worst, at = {}, {}, {}, 0
                for unit, cls, blocks, count in runs[0]["ranges"]:
                    part = per_block[at:at + blocks]
                    at += blocks
                    for key in ("", "." + cls, "." + unit):
                        amount[key] = amount.get(key, 0) + sum(part)
                        samples[key] = samples.get(key, 0) + count
                        if part:
                            worst[key] = max(worst.get(key, 0), max(part))
                for key in amount:
                    if samples[key]:
                        single("%s_%s_per_s%s" % (name, what, key), amount[key] * scale / (samples[key] / runs[0]["rate"]))
                for key in worst:
                    if not key or key[1:] in CLASSES:
                        single("worst_block_%s_%s%s" % (name, "us" if what == "ms" else "kcycles", key), worst[key] * block_scale)
    # the same for the loads: the least each one took in any run, then their mean
    if len({tuple(kind for kind, _ in r["loads"]) for r in runs}) == 1:
        for kind in ("new", "state", "switch"):
            least = [min(r["loads"][i][1] for r in runs) for i, l in enumerate(runs[0]["loads"]) if l[0] == kind]
            if least:
                single("load_quiet_%s_cpu_ms" % kind, statistics.mean(least))
    return agg


HEADLINE = [
    ("cpu_ms_per_s", "CPU ms per s of audio, all"),
    ("cpu_ms_per_s.steady", "  a model playing"),
    ("cpu_ms_per_s.fresh", "  after a project load"),
    ("cpu_ms_per_s.load", "  0.5 s after a model change"),
    ("cpu_ms_per_s.knobs", "  knobs turning"),
    ("cpu_ms_per_s.presets", "  preset switches"),
    ("cpu_ms_per_s.pedal", "  expression pedal"),
    ("cpu_ms_per_s.switch", "  1 s after a unit change"),
    ("cpu_ms_per_s.dl4", "  DL4"),
    ("cpu_ms_per_s.mm4", "  MM4"),
    ("cpu_ms_per_s.fm4", "  FM4"),
    ("quiet_ms_per_s", "quiet: CPU ms per s, all"),
    ("quiet_ms_per_s.steady", "  a model playing"),
    ("quiet_ms_per_s.fresh", "  after a project load"),
    ("quiet_ms_per_s.load", "  0.5 s after a model change"),
    ("quiet_ms_per_s.knobs", "  knobs turning"),
    ("quiet_ms_per_s.presets", "  preset switches"),
    ("quiet_ms_per_s.pedal", "  expression pedal"),
    ("quiet_ms_per_s.switch", "  1 s after a unit change"),
    ("quiet_ms_per_s.dl4", "  DL4"),
    ("quiet_ms_per_s.mm4", "  MM4"),
    ("quiet_ms_per_s.fm4", "  FM4"),
    ("quiet_Mcycles_per_s", "quiet: M cycles per s, all"),
    ("quiet_Mcycles_per_s.steady", "  a model playing"),
    ("quiet_Mcycles_per_s.fresh", "  after a project load"),
    ("quiet_Mcycles_per_s.load", "  0.5 s after a model change"),
    ("quiet_Mcycles_per_s.knobs", "  knobs turning"),
    ("quiet_Mcycles_per_s.presets", "  preset switches"),
    ("quiet_Mcycles_per_s.pedal", "  expression pedal"),
    ("quiet_Mcycles_per_s.switch", "  1 s after a unit change"),
    ("quiet_Mcycles_per_s.dl4", "  DL4"),
    ("quiet_Mcycles_per_s.mm4", "  MM4"),
    ("quiet_Mcycles_per_s.fm4", "  FM4"),
    ("typical_ms_per_s", "typical: CPU ms per s, all"),
    ("typical_ms_per_s.steady", "  a model playing"),
    ("typical_ms_per_s.fresh", "  after a project load"),
    ("typical_ms_per_s.load", "  0.5 s after a model change"),
    ("worst_block_us", "worst block, us"),
    ("worst_block_quiet_us", "quiet: worst block, us"),
    ("worst_block_quiet_us.steady", "  a model playing"),
    ("worst_block_quiet_us.load", "  after a model change"),
    ("worst_block_quiet_us.fresh", "  after a project load"),
    ("worst_block_quiet_us.knobs", "  knobs turning"),
    ("worst_block_quiet_us.presets", "  preset switches"),
    ("worst_block_quiet_us.pedal", "  expression pedal"),
    ("worst_block_quiet_us.switch", "  after a unit change"),
    ("worst_block_typical_us", "typical: worst block, us"),
    ("worst_block_quiet_kcycles", "quiet: worst block, k cycles"),
    ("worst_block_quiet_kcycles.steady", "  a model playing"),
    ("worst_block_quiet_kcycles.load", "  after a model change"),
    ("worst_block_quiet_kcycles.fresh", "  after a project load"),
    ("worst_block_quiet_kcycles.presets", "  preset switches"),
    ("worst_block_quiet_kcycles.switch", "  after a unit change"),
    ("block_p999_us", "block, 99.9th percentile, us"),
    ("block_median_us", "block, median, us"),
    ("instr_M_per_s", "instructions, M per s of audio"),
    ("instr_M_per_s.steady", "  a model playing"),
    ("cycles_M_per_s", "cycles, M per s of audio"),
    ("ipc", "instructions per cycle"),
    ("allocs_per_s", "allocations per s of audio, all"),
    ("allocs_per_s.steady", "  a model playing"),
    ("allocs_per_s.fresh", "  after a project load"),
    ("allocs_per_s.load", "  after a model change"),
    ("allocs_per_s.knobs", "  knobs turning"),
    ("alloc_kb_per_s", "allocated KiB per s of audio"),
    ("mem.rss_first_unit_kb", "RSS with one unit, KiB"),
    ("mem.heap_first_unit_kb", "heap of one unit, KiB"),
    ("mem.heap_first_tour_kb", "heap after 16 models, KiB"),
    ("mem.rss_peak_kb", "peak RSS of the run, KiB"),
    ("load_new_wall_ms", "new instance to sound, ms"),
    ("load_new_cpu_ms", "  CPU ms"),
    ("load_quiet_new_cpu_ms", "  quiet: CPU ms"),
    ("load_state_wall_ms", "project load to sound, ms"),
    ("load_state_cpu_ms", "  CPU ms"),
    ("load_quiet_state_cpu_ms", "  quiet: CPU ms"),
    ("load_switch_wall_ms", "unit change to sound, ms"),
    ("load_switch_cpu_ms", "  CPU ms"),
    ("load_quiet_switch_cpu_ms", "  quiet: CPU ms"),
    ("run_cpu_s", "whole run, CPU s"),
    ("run_wall_s", "whole run, wall s"),
]


def fmt(x):
    if abs(x) >= 10000:
        return "%.0f" % x
    if abs(x) >= 100:
        return "%.1f" % x
    return "%.3f" % x


def print_one(agg, title):
    print("%-34s %10s %10s %10s %8s" % (title, "median", "min", "max", "spread"))
    for key, label in HEADLINE:
        if key in agg:
            a = agg[key]
            spread = (a["max"] - a["min"]) / a["median"] * 100 if a["median"] else 0.0
            print("%-34s %10s %10s %10s %7.2f%%" % (label, fmt(a["median"]), fmt(a["min"]), fmt(a["max"]), spread))


def print_two(a, b, name_a, name_b):
    print("%-34s %10s %10s %8s   %8s %19s %19s" % ("median of the runs", name_a[:10], name_b[:10], "B/A-1", "min B/A-1", "A min..max", "B min..max"))
    for key, label in HEADLINE:
        if key in a and key in b:
            x, y = a[key], b[key]
            d = (y["median"] / x["median"] - 1) * 100 if x["median"] else 0.0
            dmin = (y["min"] / x["min"] - 1) * 100 if x["min"] else 0.0
            print("%-34s %10s %10s %+7.2f%%   %+7.2f%% %19s %19s" % (label, fmt(x["median"]), fmt(y["median"]), d, dmin,
                  fmt(x["min"]) + ".." + fmt(x["max"]), fmt(y["min"]) + ".." + fmt(y["max"])))


def one_line(r):
    m = r["metrics"]
    return "%.3f ms/s, %.1f M cycles/s, %.3f instructions per cycle, worst block %.0f us" % (
        m["cpu_ms_per_s"], m.get("cycles_M_per_s", 0.0), m.get("ipc", 0.0), m["worst_block_us"])


def save(path, payload):
    if path:
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        with open(path, "w") as f:
            json.dump(payload, f, indent=1)


def cmd_run(args):
    ref = read_reference()
    cpu = pick_cpu(args.cpu)
    guard = Guard(args.dir, cpu, not args.no_guard)
    print("%s on cpu %d (%s), %d runs" % (args.dir, cpu, guard, args.n), file=sys.stderr)
    runs, ok = [], True
    try:
        for i in range(args.n):
            r = run_once(args.dir, cpu)
            ok &= check_hashes(r["hashes"], ref, "run %d" % (i + 1))
            print("  run %d: %s" % (i + 1, one_line(r)), file=sys.stderr)
            runs.append(r)
    finally:
        guard.stop()
    agg = aggregate(runs)
    print_one(agg, os.path.basename(os.path.normpath(args.dir)))
    save(args.save, {"dir": args.dir, "cpu": cpu, "guard": guard.cpus, "agg": agg})
    print("hashes: %s" % ("the same as the reference" if ok else "DIFFERENT"))
    return 0 if ok else 1


def cmd_ab(args):
    ref = read_reference()
    cpu = pick_cpu(args.cpu)
    guard = Guard(args.b, cpu, not args.no_guard)
    print("A = %s, B = %s, cpu %d (%s), %d runs each by turns" % (args.a, args.b, cpu, guard, args.n), file=sys.stderr)
    runs = {"a": [], "b": []}
    ok = True
    try:
        for i in range(args.n):
            # A B, B A, A B ...: neither is always the one that runs first
            for which in (("a", "b") if i % 2 == 0 else ("b", "a")):
                r = run_once(args.a if which == "a" else args.b, cpu)
                ok &= check_hashes(r["hashes"], ref, "%s run %d" % (which.upper(), i + 1))
                print("  %s %d: %s" % (which.upper(), i + 1, one_line(r)), file=sys.stderr)
                runs[which].append(r)
    finally:
        guard.stop()
    a, b = aggregate(runs["a"]), aggregate(runs["b"])
    print_two(a, b, "A", "B")
    save(args.save, {"a": {"dir": args.a, "agg": a}, "b": {"dir": args.b, "agg": b}, "cpu": cpu, "guard": guard.cpus})
    print("hashes: %s" % ("the same as the reference" if ok else "DIFFERENT"))
    return 0 if ok else 1


def cmd_show(args):
    files = [json.load(open(f)) for f in args.files]
    if len(files) == 1:
        d = files[0]
        if "agg" in d:
            print_one(d["agg"], os.path.basename(args.files[0]))
        else:
            print_two(d["a"]["agg"], d["b"]["agg"], "A", "B")
    else:
        pick = lambda d: d["agg"] if "agg" in d else d["b"]["agg"]
        print_two(pick(files[0]), pick(files[1]), "first", "second")
    return 0


def cmd_render(args):
    exe = os.path.join(args.dir, "fw4bench")
    p = subprocess.run([exe, "render"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    if p.returncode != 0:
        sys.exit("fw4bench render failed (%d)" % p.returncode)
    hashes = dict(line.split() for line in p.stdout.decode().splitlines() if len(line.split()) == 2)
    if args.update:
        # the benchmark's own renders are part of the reference: one run gives them
        r = run_once(args.dir, pick_cpu(args.cpu))
        hashes.update(r["hashes"])
        with open(REFERENCE, "w") as f:
            f.write("# What fw4bench plays, as SHA-256 of the samples, and for the pedal on its own what it shows and keeps\n")
            f.write("# (-state). A change to the emulation or to the plugin's audio path has to leave these lines as they are.\n")
            f.write("# The -clocks lines are the instruction counts the emulation stopped at: they may move, and it is said\n")
            f.write("# when they do. Written by tools/bench.py render --update\n")
            for name, h in hashes.items():
                f.write("%s  %s\n" % (name, h))
        print("wrote %d hashes to %s" % (len(hashes), REFERENCE))
        return 0
    ref = read_reference()
    ok = check_hashes(hashes, ref, "render")
    missing = [n for n in ref if n not in hashes and not n.startswith("bench-")]
    for n in missing:
        print("MISSING %s" % n, file=sys.stderr)
    print("%d renders: %s" % (len(hashes), "the same as the reference" if ok and not missing else "DIFFERENT"))
    return 0 if ok and not missing else 1


def cmd_sizes(args):
    build = args.build
    files = {
        "VST3 Box4.so": os.path.join(build, "FW4_artefacts", "Release", "VST3", "Box4.vst3", "Contents", "x86_64-linux", "Box4.so"),
        "Standalone Box4": os.path.join(build, "FW4_artefacts", "Release", "Standalone", "Box4"),
        "libfw4bench.so": os.path.join(build, "bench", "libfw4bench.so"),
    }
    out = {}
    for name, path in files.items():
        if not os.path.exists(path):
            continue
        tmp = tempfile.mkdtemp(prefix="fw4size-")
        try:
            stripped = os.path.join(tmp, "s")
            subprocess.run(["strip", "-o", stripped, path], check=True)
            text = subprocess.run(["size", path], stdout=subprocess.PIPE, check=True).stdout.decode().splitlines()[1].split()
            out[name] = {"bytes": os.path.getsize(path), "stripped": os.path.getsize(stripped), "text": int(text[0]), "data": int(text[1]), "bss": int(text[2])}
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        print("%-16s %10d bytes, stripped %10d (text %d, data %d, bss %d)" % (name, out[name]["bytes"], out[name]["stripped"], int(text[0]), int(text[1]), int(text[2])))
    vst = files["VST3 Box4.so"]
    if os.path.exists(vst):
        # the time a host waits for dlopen (relocations and static constructors), each time in a new process
        code = "import ctypes,time,sys;t=time.perf_counter();ctypes.CDLL(sys.argv[1], mode=ctypes.RTLD_GLOBAL);print((time.perf_counter()-t)*1e3)"
        cpu = pick_cpu(args.cpu)
        times = []
        for _ in range(args.n):
            p = subprocess.run(["taskset", "-c", str(cpu), sys.executable, "-c", code, vst], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            if p.returncode == 0:
                times.append(float(p.stdout.decode().split()[0]))
        if times:
            out["dlopen_ms"] = {"median": statistics.median(times), "min": min(times), "max": max(times)}
            print("dlopen of the VST3: median %.2f ms (min %.2f, max %.2f, %d times)" % (statistics.median(times), min(times), max(times), len(times)))
    save(args.save, out)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p, n):
        p.add_argument("--cpu", default=os.environ.get("FW4BENCH_CPU", "auto"), help="processor to run on (default: the least busy core)")
        p.add_argument("-n", type=int, default=n, help="runs (of each build)")
        p.add_argument("--save", help="write the result to this file")
        p.add_argument("--no-guard", action="store_true", help="leave the other hardware thread of the core to the scheduler")

    p = sub.add_parser("run")
    p.add_argument("dir", nargs="?", default=DEFAULT_DIR)
    common(p, 7)
    p.set_defaults(func=cmd_run)

    p = sub.add_parser("ab")
    p.add_argument("a")
    p.add_argument("b")
    common(p, 7)
    p.set_defaults(func=cmd_ab)

    p = sub.add_parser("show")
    p.add_argument("files", nargs="+")
    p.set_defaults(func=cmd_show)

    p = sub.add_parser("render")
    p.add_argument("dir", nargs="?", default=DEFAULT_DIR)
    p.add_argument("--update", action="store_true", help="write the reference instead of comparing with it")
    p.add_argument("--cpu", default=os.environ.get("FW4BENCH_CPU", "auto"))
    p.set_defaults(func=cmd_render)

    p = sub.add_parser("sizes")
    p.add_argument("build", nargs="?", default=os.path.join(ROOT, "plugin", "build-perf"))
    common(p, 15)
    p.set_defaults(func=cmd_sizes)

    args = ap.parse_args()
    os.environ["LC_ALL"] = "C"
    sys.exit(args.func(args))


if __name__ == "__main__":
    main()
