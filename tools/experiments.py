#!/usr/bin/env python3
"""Runs the latency experiments of docs/latency.md and prints the tables as Markdown.

    tools/experiments.py [--build build] [--seconds 20] [--only NAME_SUBSTRING] [--json FILE]
    tools/experiments.py --render FILE        print the tables again from saved reports
    tools/experiments.py --stall              freeze the viewer for 150 ms: recovery of each playout mode (with a
                                              figure), and what drop-on-latency does to the same freeze

Each row starts video-sender and a headless video-viewer on the loopback interface, lets the
stream settle, measures for a fixed time and reads the viewer's JSON report.
"""

import argparse
import json
import os
import re
import signal
import subprocess
import sys
import time

ROWS = [
    # (group, label, sender arguments, viewer arguments)
    ("receiver", "GStreamer defaults", "", "--default-pipeline"),
    ("receiver", "low latency, paced, jitter buffer 50 ms", "", "--paced --jitter 50"),
    ("receiver", "low latency, paced, jitter buffer 20 ms", "", "--paced --jitter 20"),
    ("receiver", "low latency, immediate, jitter buffer 20 ms", "", "--jitter 20"),
    ("receiver", "low latency, immediate, jitter buffer 0 ms", "", "--jitter 0"),
    ("decoder", "slice threads (the viewer's setting)", "", "--jitter 20"),
    ("decoder", "frame threads, 2", "", "--jitter 20 --decoder 'avdec_h264 thread-type=frame max-threads=2'"),
    ("decoder", "frame threads, 4", "", "--jitter 20 --decoder 'avdec_h264 thread-type=frame max-threads=4'"),
    ("encoder", "zero-latency encoder, low-latency viewer", "", "--jitter 20"),
    ("encoder", "buffered encoder, low-latency viewer", "--buffered", "--jitter 20"),
    ("encoder", "buffered encoder, default viewer", "--buffered", "--default-pipeline"),
    ("rtsp", "RTSP, rtspsrc defaults", "--rtsp {rtsp_port}", "--default-pipeline"),
    ("rtsp", "RTSP, low latency, immediate, 30 frames/s", "--rtsp {rtsp_port}", "--jitter 20"),
    ("rtsp", "RTSP, low latency, immediate, 60 frames/s", "--rtsp {rtsp_port} --fps 60", "--jitter 20"),
    ("size", "640 x 360, 30 frames/s, 1.5 Mbit/s", "--width 640 --height 360 --bitrate 1500", "--jitter 20"),
    ("size", "1280 x 720, 30 frames/s, 4 Mbit/s", "", "--jitter 20"),
    ("size", "1280 x 720, 60 frames/s, 6 Mbit/s", "--fps 60 --bitrate 6000", "--jitter 20"),
    ("size", "1920 x 1080, 30 frames/s, 8 Mbit/s", "--width 1920 --height 1080 --bitrate 8000", "--jitter 20"),
    ("overload", "decoder too slow (45 ms per frame), GStreamer defaults", "",
     "--default-pipeline --decoder 'avdec_h264 ! identity sleep-time=45000'"),
    ("overload", "decoder too slow (45 ms per frame), this viewer", "",
     "--jitter 20 --decoder 'avdec_h264 thread-type=slice ! identity sleep-time=45000'"),
    ("link", "clean link, immediate, jitter buffer 20 ms", "", "--jitter 20"),
    ("link", "2 % packet loss, immediate, jitter buffer 20 ms", "--loss 0.02", "--jitter 20"),
    ("link", "0-30 ms delay, order kept, immediate, jitter buffer 20 ms", "--jitter 30", "--jitter 20"),
    ("link", "0-30 ms delay, reordering, immediate, jitter buffer 0 ms", "--jitter 30 --reorder", "--jitter 0"),
    ("link", "0-30 ms delay, reordering, immediate, jitter buffer 50 ms", "--jitter 30 --reorder", "--jitter 50"),
    ("link", "0-30 ms delay, reordering, immediate, jitter buffer 100 ms", "--jitter 30 --reorder", "--jitter 100"),
    ("link", "0-30 ms delay, reordering, paced, jitter buffer 50 ms", "--jitter 30 --reorder", "--paced --jitter 50"),
]

TITLES = {
    "receiver": "Receiver settings (1280 x 720, 30 frames/s, 4 Mbit/s, UDP)",
    "decoder": "Decoder threading",
    "encoder": "Encoder settings",
    "rtsp": "RTSP",
    "size": "Picture size and frame rate",
    "overload": "A machine that cannot keep up",
    "link": "An imperfect link",
}


def fmt(value):
    """A latency cell. The viewer's histogram covers 5 s; beyond that only the maximum is exact."""
    return "> 5000" if value >= 5000.0 else f"{value:.1f}"


def run_row(build, port, sender_args, viewer_args, seconds, warmup=3.0, stall_ms=0, dump=None):
    rtsp_port = port + 1000
    sender_args = sender_args.format(rtsp_port=rtsp_port)
    is_rtsp = "--rtsp" in sender_args
    uri = f"rtsp://127.0.0.1:{rtsp_port}/live" if is_rtsp else f"udp://127.0.0.1:{port}"
    sender = subprocess.Popen(f"exec {build}/video-sender --port {port} --seconds {int(seconds + warmup + 40)} {sender_args}",
                              shell=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.0 if is_rtsp else 0.3)
    command = f"exec {build}/video-viewer --uri {uri} --bench {seconds} --warmup {warmup} --json {viewer_args}"
    if dump:
        command += f" --dump {dump}"
    viewer = subprocess.Popen(command, shell=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    try:
        if stall_ms:
            # Freeze the viewer in the middle of the measurement, the way a busy machine would.
            time.sleep(warmup + seconds * 0.5 + 1.0)
            viewer.send_signal(signal.SIGSTOP)
            time.sleep(stall_ms / 1000.0)
            viewer.send_signal(signal.SIGCONT)
        out, _ = viewer.communicate(timeout=seconds + warmup + 60)
    finally:
        sender.kill()
        sender.wait()
        if viewer.poll() is None:
            viewer.kill()
    lines = [line for line in out.splitlines() if line.startswith("{")]
    return json.loads(lines[-1]) if lines else None


def stall_experiment(build, figure, stall_ms=150, repeats=3):
    """Freezes the viewer for a moment and records how each playout mode recovers."""
    traces, reports = {}, {}
    for name, viewer_args in (("immediate", "--jitter 20"), ("paced", "--paced --jitter 20")):
        dump = f"/tmp/stall-{name}.txt"
        r = run_row(build, 5790 if name == "immediate" else 5791, "", viewer_args, 8.0, stall_ms=stall_ms, dump=dump)
        if r is None:
            print(f"{name}: no video")
            return
        reports[name] = r
        with open(dump) as f:
            traces[name] = [float(line) for line in f if line.strip()]
    print(f"\n### Recovery after a {stall_ms} ms freeze of the viewer\n")
    print("| Playout | latency before | worst frame | frames until back to normal | frames damaged or missing |")
    print("|---|---:|---:|---:|---:|")
    aligned = {}
    for name, trace in traces.items():
        ordered = sorted(trace)
        base = ordered[len(ordered) // 2]
        limit = max(1.5 * base, base + 5.0)
        peak = max(range(len(trace)), key=lambda i: trace[i])  # the freeze is the largest event in the trace
        # Back to normal: the first frame after the peak from which five frames in a row are below the limit.
        back = next((i for i in range(peak, len(trace) - 5) if all(v < limit for v in trace[i:i + 5])), len(trace))
        print(f"| {name} | {base:.1f} ms | {trace[peak]:.0f} ms | {back - peak} | {reports[name]['damaged'] + reports[name]['missing']} |")
        aligned[name] = (peak, trace)
    sys.stdout.flush()

    # The same freeze with the jitter buffer's drop-on-latency option, which the viewer does not use.
    print(f"\n### The same freeze with and without drop-on-latency (immediate playout, {repeats} runs each)\n")
    print("| Jitter buffer | frames damaged | frames that never arrived | packets reported lost |")
    print("|---|---:|---:|---:|")
    for label, extra in (("`latency=20` (the viewer's setting)", ""), ("`latency=20 drop-on-latency=true`", " --drop-on-latency")):
        runs = [run_row(build, 5792 + i, "", "--jitter 20" + extra, 8.0, stall_ms=stall_ms) for i in range(repeats)]
        runs = [r for r in runs if r is not None]
        cells = [", ".join(str(r[key]) for r in runs) for key in ("damaged", "missing", "lost_packets")]
        print(f"| {label} | {cells[0]} | {cells[1]} | {cells[2]} |")
        sys.stdout.flush()

    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return
    fig, ax = plt.subplots(figsize=(9.0, 3.6), dpi=160)
    colors = {"immediate": "#1f9d6b", "paced": "#d9822b"}
    for name, (first, trace) in aligned.items():
        xs = [i - first for i in range(len(trace))]
        ax.plot(xs, trace, label=f"{name} playout", color=colors[name], linewidth=1.8)
    ax.set_xlim(-15, 75)
    ax.set_ylim(0, None)
    ax.set_xlabel("frames since the freeze ended (30 frames = 1 s of video)")
    ax.set_ylabel("latency of each frame (ms)")
    ax.set_title(f"Recovery after the viewer is frozen for {stall_ms} ms (1280 x 720, 30 frames/s, jitter buffer 20 ms)", fontsize=10)
    ax.grid(True, color="#dddddd", linewidth=0.6)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.legend(frameon=False)
    fig.tight_layout()
    fig.savefig(figure)
    print(f"\nfigure written to {figure}")


def print_heading(group):
    print(f"\n### {TITLES[group]}\n")
    if group in ("link", "overload"):
        print("| Link and settings | p50 | p95 | max | decoded | damaged | never arrived | packets lost |")
        print("|---|---:|---:|---:|---:|---:|---:|---:|")
    else:
        print("| Configuration | min | p50 | p95 | p99 | max | frames/s |")
        print("|---|---:|---:|---:|---:|---:|---:|")


def check_accounting(r):
    """Every frame the sender numbered was either decoded or never arrived. If the two add up to
    more than was sent, the viewer accepted a timestamp it should not have (this is how the
    too-short checksum of the first version was found). The slack is the change in delay across
    the run, which shifts the window of frame numbers the viewer saw, plus the two ends."""
    fps = r.get("sent_fps", 60.0 if "60 frames/s" in r["label"] else 30.0)
    sent = r["seconds"] * fps
    slack = (r["max"] - r["min"]) * fps / 1000.0 + 3
    if r["frames"] + r["missing"] > sent + slack or r["stamped"] + r["damaged"] > r["frames"]:
        sys.exit(f"the frame accounting of '{r['label']}' does not add up: {r['frames']} decoded + {r['missing']} never arrived, "
                 f"{sent:.0f} sent, {r['stamped']} stamped, {r['damaged']} damaged")


def print_row(r):
    label, group = r["label"], r["group"]
    check_accounting(r)
    p50, p95, p99 = (min(r[k], r["max"]) for k in ("p50", "p95", "p99"))  # a bucket's upper edge can exceed the largest sample
    if group in ("link", "overload"):
        # No latency without a single readable timestamp.
        latency = f"{fmt(p50)} | {fmt(p95)} | {r['max']:.1f}" if r["stamped"] else "- | - | -"
        print(f"| {label} | {latency} | {r['frames']} | {r['damaged']} | {r['missing']} | {r['lost_packets']} |")
    else:
        print(f"| {label} | {r['min']:.1f} | {fmt(p50)} | {fmt(p95)} | {fmt(p99)} | {r['max']:.1f} | {r['fps']:.1f} |")
    sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default="build")
    parser.add_argument("--seconds", type=float, default=20.0)
    parser.add_argument("--only", default="")
    parser.add_argument("--json", default="", help="also write every report to this file")
    parser.add_argument("--render", default="", help="print the tables from a file written with --json instead of measuring")
    parser.add_argument("--stall", action="store_true", help="only the freeze-and-recover experiment")
    parser.add_argument("--figure", default="docs/img/stall-recovery.png")
    args = parser.parse_args()
    if args.stall:
        stall_experiment(args.build, args.figure)
        return
    if args.render:
        current = None
        with open(args.render) as f:
            for r in json.load(f):
                if r["group"] != current:
                    current = r["group"]
                    print_heading(current)
                print_row(r)
        return

    port = 5700
    reports = []
    current = None
    for group, label, sender_args, viewer_args in ROWS:
        if args.only and args.only not in group and args.only not in label:
            continue
        if group != current:
            current = group
            print_heading(group)
        port += 1
        r = run_row(args.build, port, sender_args, viewer_args, args.seconds)
        if r is None:
            print(f"| {label} | no video | | | | | |")
            sys.stdout.flush()
            continue
        r["label"], r["group"] = label, group
        fps = re.search(r"--fps (\d+)", sender_args)
        r["sent_fps"] = float(fps.group(1)) if fps else 30.0
        reports.append(r)
        print_row(r)
        time.sleep(0.5)
    if args.json:
        with open(args.json, "w") as f:
            json.dump(reports, f, indent=1)


if __name__ == "__main__":
    os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    main()
