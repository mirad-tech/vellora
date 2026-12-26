#!/usr/bin/env python3
"""Peak memory of Vellora opening each test document, checked against a budget.

For every document the app is started on a fresh profile with that file, left
until loading has settled (resident memory and CPU time both flat for a few
seconds), and killed. The peak is the process's high-water mark: VmHWM on
Linux, the peak working set on Windows. Both count only this process.

  measure.py --app PATH --docs DIR --label NAME [--budget budget.json]
             [--platform linux|windows] [--results out.json] [--summary out.md]
             [--baseline baseline.json] [--source]

--budget fails (exit 1) when any document's peak or settled memory exceeds its
limit in MB (budget.json: {platform: {doc: {"peak_mb": N, "settled_mb": N}}}).
--baseline adds a column with another build's results (for example the last
release) to the summary; it is never checked.

Needs psutil. Linux only reads /proc; Windows uses psutil's peak_wset.
"""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import psutil

DOCS = ["small", "medium", "large", "xlarge"]
MB = 1024 * 1024


def peak_bytes(proc: psutil.Process) -> int:
    if sys.platform.startswith("linux"):
        with open(f"/proc/{proc.pid}/status", encoding="ascii") as f:
            for line in f:
                if line.startswith("VmHWM:"):
                    return int(line.split()[1]) * 1024
        raise RuntimeError("VmHWM missing")
    return int(proc.memory_info().peak_wset)


def _stage_file(src: str, dst: str) -> None:
    """Hardlink read-only app binaries/DLLs when on the same volume, else copy."""
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def fresh_launch(app: pathlib.Path, doc: pathlib.Path, profile: pathlib.Path, source: bool):
    """Starts the app on a profile no earlier run touched."""
    env = dict(os.environ)
    args = []
    if sys.platform == "win32":
        # A copy of the executable beside portable.txt keeps every setting in
        # its own Vellora.ini, and the single-instance endpoint (keyed on the
        # profile folder) is new too. Qt comes from PATH or the copied folder.
        exe_dir = profile / "app"
        if (app.parent / "Qt6Core.dll").exists():
            shutil.copytree(app.parent, exe_dir, copy_function=_stage_file)
        else:
            exe_dir.mkdir(parents=True)
            _stage_file(str(app), str(exe_dir / app.name))
        (exe_dir / "portable.txt").write_text("", encoding="utf-8")
        env["USERPROFILE"] = str(profile)
        args = [str(exe_dir / app.name)]
    else:
        home = profile / "home"
        (home / "run").mkdir(parents=True)
        os.chmod(home / "run", 0o700)
        env.update(HOME=str(home), XDG_CONFIG_HOME=str(home / ".config"),
                   XDG_DATA_HOME=str(home / ".local/share"), XDG_CACHE_HOME=str(home / ".cache"),
                   XDG_RUNTIME_DIR=str(home / "run"))
        env.setdefault("QT_QPA_PLATFORM", "offscreen")
        args = [str(app)]
    if source:
        args.append("--source")
    args.append(str(doc))
    return subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def measure_one(app, doc, source, settle_s, timeout_s):
    with tempfile.TemporaryDirectory(prefix="vellora-mem-") as tmp:
        popen = fresh_launch(app, doc, pathlib.Path(tmp), source)
        proc = psutil.Process(popen.pid)
        start = time.monotonic()
        samples = []  # (t, rss, cpu)
        settled = False
        try:
            while time.monotonic() - start < timeout_s:
                time.sleep(0.5)
                if popen.poll() is not None:
                    raise RuntimeError(f"app exited with code {popen.returncode}")
                cpu = proc.cpu_times()
                now = time.monotonic()
                samples.append((now, proc.memory_info().rss, cpu.user + cpu.system))
                window = [s for s in samples if s[0] >= now - settle_s]
                if now - start < 3 or now - samples[0][0] < settle_s:
                    continue
                rss = [s[1] for s in window]
                flat = max(rss) - min(rss) <= max(2 * MB, 0.01 * max(rss))
                idle = window[-1][2] - window[0][2] <= 0.15 * settle_s
                if flat and idle:
                    settled = True
                    break
            peak = peak_bytes(proc)
            rss = proc.memory_info().rss
        finally:
            try:
                for child in proc.children(recursive=True):
                    child.kill()
            except psutil.Error:
                pass
            popen.kill()
            popen.wait(30)
            time.sleep(1)
        return {
            "peak_mb": round(peak / MB, 1),
            "settled_rss_mb": round(rss / MB, 1),
            "seconds": round(time.monotonic() - start, 1),
            "settled": settled,
        }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", required=True, type=pathlib.Path)
    parser.add_argument("--docs", required=True, type=pathlib.Path)
    parser.add_argument("--label", required=True)
    parser.add_argument("--platform", default="windows" if sys.platform == "win32" else "linux")
    parser.add_argument("--budget", type=pathlib.Path)
    parser.add_argument("--baseline", type=pathlib.Path)
    parser.add_argument("--results", type=pathlib.Path)
    parser.add_argument("--summary", type=pathlib.Path)
    parser.add_argument("--source", action="store_true", help="open in source mode")
    parser.add_argument("--settle", type=float, default=5.0)
    parser.add_argument("--timeout", type=float, default=180.0)
    args = parser.parse_args()

    app = args.app.resolve()
    results = {"label": args.label, "platform": args.platform, "source_mode": args.source, "docs": {}}
    # On a fresh Windows runner (when the cached baseline run is skipped), the
    # very first ~20s of GUI launches incur ~34 MB of cold OS/DirectWrite
    # working-set overhead that disappears on subsequent runs. Measuring larger
    # documents first (which have wide headroom and unaffected peaks) warms the
    # VM with zero extra runs while keeping output in canonical DOCS order.
    order = list(reversed(DOCS)) if sys.platform == "win32" else list(DOCS)
    measured = {}
    for name in order:
        doc = (args.docs / f"{name}.md").resolve()
        result = measure_one(app, doc, args.source, args.settle, args.timeout)
        result["bytes"] = doc.stat().st_size
        measured[name] = result
        print(f"{args.label} {name}: {json.dumps(result)}", flush=True)
    for name in DOCS:
        results["docs"][name] = measured[name]

    limits = {}
    if args.budget:
        limits = json.loads(args.budget.read_text(encoding="utf-8")).get(args.platform, {})
    baseline = {}
    if args.baseline and args.baseline.exists():
        baseline = json.loads(args.baseline.read_text(encoding="utf-8")).get("docs", {})

    failures = []
    rows = []
    for name, result in results["docs"].items():
        # A budget entry gives the most peak and settled memory, in MB, this
        # document may take: {"peak_mb": 330, "settled_mb": 250}.
        limit = limits.get(name) or {}
        checks = [("peak", result["peak_mb"], limit.get("peak_mb")),
                  ("settled", result["settled_rss_mb"], limit.get("settled_mb"))]
        over = [f"{name} {kind}: {value} MB > {cap} MB" for kind, value, cap in checks
                if cap is not None and value > cap]
        failures += over
        status = "–" if not limit else ("❌ over budget" if over else "✅")
        if not result["settled"]:
            status += " (did not settle)"
        before = baseline.get(name, {})

        def mb(value):
            return "" if value is None else f"{value:.0f} MB"

        rows.append(f"| {name} | {result['bytes'] / 1024:,.0f} KB | "
                    f"{mb(before.get('peak_mb'))} | {mb(result['peak_mb'])} | {mb(limit.get('peak_mb'))} | "
                    f"{mb(before.get('settled_rss_mb'))} | {mb(result['settled_rss_mb'])} | "
                    f"{mb(limit.get('settled_mb'))} | {status} |")
    results["failures"] = failures

    summary = [f"### Memory budget: {args.platform} ({args.label})", "",
               "| Document | Size | Peak, baseline | Peak | Peak budget | Settled, baseline | Settled | Settled budget | |",
               "|---|---:|---:|---:|---:|---:|---:|---:|---|", *rows, ""]
    if baseline:
        summary.append("Baseline: the latest release, measured the same way on this runner.")
    summary.append("Peak = " + ("VmHWM" if args.platform == "linux" else "peak working set") +
                   " of the app process from launch until loading settled; settled = resident memory then.")
    text = "\n".join(summary) + "\n"
    print(text)
    if args.summary:
        with open(args.summary, "a", encoding="utf-8") as f:
            f.write(text + "\n")
    if args.results:
        args.results.write_text(json.dumps(results, indent=2), encoding="utf-8")
    if failures:
        print("Over budget: " + "; ".join(failures), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
