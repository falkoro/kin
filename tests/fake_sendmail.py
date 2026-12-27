#!/usr/bin/env python3
"""A sendmail that sends nothing: fake_sendmail.py <folder> [args…].

Each run writes what it was given to <folder>/<n>.json: its arguments and the
message from stdin. <folder>/mode says how it ends: "ok" (the default), an exit
code, "killed" (as by a signal), or "wait" (until <folder>/go is there)."""

import json
import os
import pathlib
import signal
import sys
import time

folder = pathlib.Path(sys.argv[1])
message = sys.stdin.buffer.read()
number = len(list(folder.glob("*.json"))) + 1
partial = folder / f"{number}.part"
partial.write_text(json.dumps({"args": sys.argv[2:], "message": message.decode("latin-1")}))
partial.rename(folder / f"{number}.json")

mode = (folder / "mode").read_text().strip() if (folder / "mode").exists() else "ok"
if mode == "wait":
    deadline = time.time() + 20
    while not (folder / "go").exists() and time.time() < deadline:
        time.sleep(0.02)
elif mode == "killed":
    os.kill(os.getpid(), signal.SIGKILL)
elif mode != "ok":
    print("the made-up server said no", file=sys.stderr)
    sys.exit(int(mode))
