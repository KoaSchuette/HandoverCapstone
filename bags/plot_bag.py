#!/usr/bin/env python3
"""Plot a go_home rosbag to find where the jitter comes from.

Usage (from the repo root, with ROS sourced):
    python3 bags/plot_bag.py bags/gohome_real_1
    python3 bags/plot_bag.py bags/gohome_real_1 --png out.png   # save instead of show

Panels (all share one time axis, seconds from bag start):
  1. Joint positions: commanded (dashed) vs measured (solid)
  2. Joint velocities from /joint_states (jitter shows up here as spikes / sawtooth)
  3. Gaps between messages (ms) for each stream -- a late command shows as a spike
  4. Servo status code + the joint jog commands that drive Servo
"""
import argparse
import sys
from collections import defaultdict

import numpy as np
import matplotlib


def _display_works():
    try:
        import tkinter
        tkinter.Tk().destroy()
        return True
    except Exception:
        return False


NO_DISPLAY = "--png" not in sys.argv and not _display_works()
if "--png" in sys.argv or NO_DISPLAY:
    matplotlib.use("Agg")  # no display needed when saving to a file
import matplotlib.pyplot as plt
import rosbag2_py
from rclpy.serialization import deserialize_message
from rosidl_runtime_py.utilities import get_message

TOPICS = [
    "/joint_states",
    "/forward_position_controller/commands",
    "/servo_node/status",
    "/servo_node/delta_joint_cmds",
]


def read_bag(path):
    reader = rosbag2_py.SequentialReader()
    reader.open(
        rosbag2_py.StorageOptions(uri=path, storage_id=""),
        rosbag2_py.ConverterOptions("cdr", "cdr"),
    )
    types = {t.name: t.type for t in reader.get_all_topics_and_types()}
    msg_cls = {t: get_message(types[t]) for t in TOPICS if t in types}
    data = defaultdict(list)  # topic -> [(t_ns, msg)]
    while reader.has_next():
        topic, raw, t_ns = reader.read_next()
        if topic in msg_cls:
            data[topic].append((t_ns, deserialize_message(raw, msg_cls[topic])))
    return data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bag")
    ap.add_argument("--png", help="save figure to this file instead of showing it")
    args = ap.parse_args()
    if NO_DISPLAY:
        args.png = args.bag.rstrip("/") + ".png"
        print(f"no display available -> saving to {args.png} instead (open it in VS Code)")

    data = read_bag(args.bag)
    if not data["/joint_states"]:
        sys.exit("no /joint_states in bag")
    t0 = min(v[0][0] for v in data.values() if v)
    sec = lambda ns: (ns - t0) * 1e-9

    # --- joint states (reorder by name so columns are stable) ---
    names = list(data["/joint_states"][0][1].name)
    js_t = np.array([sec(t) for t, _ in data["/joint_states"]])
    js_p = np.array([[dict(zip(m.name, m.position))[n] for n in names]
                     for _, m in data["/joint_states"]])
    js_v = np.array([[dict(zip(m.name, m.velocity)).get(n, np.nan) for n in names]
                     for _, m in data["/joint_states"]])

    cmd = data["/forward_position_controller/commands"]
    cmd_t = np.array([sec(t) for t, _ in cmd])
    cmd_p = np.array([list(m.data) for _, m in cmd]) if cmd else np.empty((0, 6))

    fig, ax = plt.subplots(4, 1, sharex=True, figsize=(14, 12))
    colors = plt.cm.tab10.colors

    # 1. position: command vs measured
    for i, n in enumerate(names):
        short = n.replace("_joint", "")
        ax[0].plot(js_t, js_p[:, i], color=colors[i], lw=1, label=short)
    # forward_position_controller order is the controller's joint order; assume
    # it matches the standard UR order. Check the yaml if lines look swapped.
    ur_order = ["shoulder_pan_joint", "shoulder_lift_joint", "elbow_joint",
                "wrist_1_joint", "wrist_2_joint", "wrist_3_joint"]
    for j, n in enumerate(ur_order):
        if n in names and len(cmd_p):
            i = names.index(n)
            ax[0].plot(cmd_t, cmd_p[:, j], "--", color=colors[i], lw=1)
    ax[0].set_ylabel("position (rad)\nsolid=measured, dashed=cmd")
    ax[0].legend(ncol=6, fontsize=8, loc="upper right")

    # 2. velocity
    for i, n in enumerate(names):
        ax[1].plot(js_t, js_v[:, i], color=colors[i], lw=0.8)
    ax[1].set_ylabel("measured vel (rad/s)")

    # 3. inter-message gaps
    for topic, style in [("/joint_states", "k."),
                         ("/forward_position_controller/commands", "r."),
                         ("/servo_node/delta_joint_cmds", "b.")]:
        msgs = data.get(topic, [])
        if len(msgs) > 1:
            t = np.array([sec(x[0]) for x in msgs])
            ax[2].plot(t[1:], np.diff(t) * 1e3, style, ms=2, label=topic)
    ax[2].set_ylabel("gap since prev msg (ms)")
    ax[2].set_yscale("log")
    ax[2].legend(fontsize=8, loc="upper right")

    # 4. servo status + jog commands
    st = data.get("/servo_node/status", [])
    if st:
        ax[3].step([sec(t) for t, _ in st], [m.code for _, m in st], "k-",
                   where="post", label="servo status code")
    jog = data.get("/servo_node/delta_joint_cmds", [])
    ax3b = ax[3].twinx()
    for t_ns, m in jog:
        for jn, v in zip(m.joint_names, m.velocities):
            if jn in names:
                ax3b.plot(sec(t_ns), v, ".", ms=2, color=colors[names.index(jn)])
    ax3b.set_ylabel("jog cmd vel (rad/s)")
    ax[3].set_ylabel("servo status\n(0=OK, else warning)")
    ax[3].set_xlabel("time since bag start (s)")
    ax[3].legend(fontsize=8, loc="upper left")

    for a in ax:
        a.grid(alpha=0.3)
    fig.suptitle(args.bag)
    fig.tight_layout()

    # text summary
    print(f"bag: {args.bag}")
    for topic in TOPICS:
        msgs = data.get(topic, [])
        if len(msgs) > 1:
            dt = np.diff([x[0] for x in msgs]) * 1e-6
            print(f"  {topic:42s} n={len(msgs):6d}  median gap {np.median(dt):6.1f} ms"
                  f"  max gap {dt.max():8.1f} ms  gaps>3x median: {(dt > 3*np.median(dt)).sum()}")
    if st:
        codes = defaultdict(int)
        for _, m in st:
            codes[(m.code, m.message)] += 1
        print("  servo status codes:")
        for (c, msg), k in sorted(codes.items()):
            print(f"    code {c}: {k} msgs  {msg!r}")

    if args.png:
        fig.savefig(args.png, dpi=120)
        print(f"saved {args.png}")
    else:
        plt.show()


if __name__ == "__main__":
    main()
