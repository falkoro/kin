#!/usr/bin/env python3
"""Times `kin tell` with a real Claude Code, and `record` on loopback.

    tools/measure_agent.py [out-dir]

Run it from the repo after bin/build, on a computer where `claude -p hi`
works. It starts a throwaway `kin serve` on a free loopback port with the
board fixture (minus its last record, Sanne's quote, which the sentence below
files again), resets it before each run, and runs `kin tell` three times as
Kin starts Claude Code by default ("kin": the user's settings skipped) and
three times with `own_settings = true` ("own"), taking turns. Every line
Claude Code prints is timestamped. Then it times 20 `record` calls as a
process and 20 over HTTP. Results go to out-dir (a new temporary folder if
none is given): results.json with the medians, and one log per run.

KIN_MEASURE_AGENT replaces `claude` and KIN_MEASURE_RUNS the three runs, for
the test that keeps this script working. The token stays in memory.
"""

import json, os, pathlib, shutil, socket, statistics, subprocess, sys, tempfile, time, urllib.request

REPO = pathlib.Path(__file__).resolve().parent.parent
KIN = os.environ.get("KIN_BIN", str(REPO / "build/kin"))
FIXTURE = REPO / "tests/fixtures/board"
AGENT = os.environ.get("KIN_MEASURE_AGENT", "claude")
RUNS = int(os.environ.get("KIN_MEASURE_RUNS", "3"))
SENTENCE = "Had coffee with Sanne from Acme, she wants a quote for 40 seats before 10 Jan."
BASE = {k: v for k, v in os.environ.items() if not k.startswith(("CLAUDE", "KIN_", "XDG_"))}

out = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(tempfile.mkdtemp(prefix="kin-timing-"))
out.mkdir(parents=True, exist_ok=True)
M = pathlib.Path(tempfile.mkdtemp(prefix="kin-measure-"))
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    PORT = s.getsockname()[1]
URL = f"http://127.0.0.1:{PORT}"

pristine = M / "pristine"
shutil.copytree(FIXTURE, pristine / "Kin")
local = {**BASE, "KIN_DIR": str(pristine / "Kin"), "KIN_HOST": "board", "XDG_CONFIG_HOME": str(M / "none"),
         "XDG_CACHE_HOME": str(M / "cache-local")}
changes = json.loads(subprocess.run([KIN, "changes", "--since", "2026-12-14", "--json"], env=local, check=True,
                                    capture_output=True, text=True).stdout)["changes"]
assert changes[-1]["op"] == "record" and "Sanne" in changes[-1]["echo"], changes[-1]
subprocess.run([KIN, "undo", changes[-1]["id"], "--json"], env=local, check=True, capture_output=True)
assert "40 seats" not in (pristine / "Kin/people/sanne-bakker.md").read_text()
token = subprocess.run([KIN, "token", "add", "laptop", "--data", str(pristine)], env=BASE, check=True,
                       capture_output=True, text=True).stdout.strip()

# The agent command is this wrapper, so each line it prints gets the time
# since start; the job itself runs exactly as Kin starts it.
(M / "tee.py").write_text('''import os, subprocess, sys, time
t0 = time.time()
log = open(os.environ["KIN_MEASURE_LOG"], "a")
p = subprocess.Popen(sys.argv[1:], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
for line in p.stdout:
    log.write(f"{time.time() - t0:.3f} {line.decode(errors='replace')}")
    log.flush()
    sys.stdout.buffer.write(line)
    sys.stdout.flush()
err = p.stderr.read().decode(errors="replace")
log.write(f"{time.time() - t0:.3f} EXIT {p.wait()} {err[-500:]!r}\\n")
sys.exit(p.returncode)
''')
wrapper = M / "agent"
wrapper.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{M}/tee.py" "{AGENT}" "$@"\n')
wrapper.chmod(0o700)
for variant, extra in (("kin", ""), ("own", "own_settings = true\n")):
    cfg = M / f"config-{variant}/kin"
    cfg.mkdir(parents=True)
    (cfg / "kin.toml").write_text(f'[server]\nurl = "{URL}"\n\n[agent]\ncommand = "{wrapper}"\n{extra}')

server_env = {**BASE, "XDG_CACHE_HOME": str(M / "cache-server"), "KIN_HOST": "server"}


def serve():
    data = M / "data"
    if data.exists():
        shutil.rmtree(data)
    shutil.copytree(pristine, data)
    p = subprocess.Popen([KIN, "serve", "--data", str(data), "--port", str(PORT)], env=server_env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        if subprocess.run([KIN, "health", "--url", URL], env=BASE, capture_output=True).returncode == 0:
            return p
        time.sleep(0.05)
    sys.exit("the throwaway server didn't start")


def stream(log):
    events = []
    for line in log.read_text().splitlines():
        t, _, rest = line.partition(" ")
        if rest.startswith("EXIT"):
            events.append((float(t), {"type": "exit", "text": rest}))
            continue
        try:
            events.append((float(t), json.loads(rest)))
        except json.JSONDecodeError:
            events.append((float(t), {"type": "unparsed", "text": rest[:200]}))

    def uses(e):
        return [c for c in e.get("message", {}).get("content", []) if c.get("type") == "tool_use"]

    init = next(((t, e) for t, e in events if e.get("type") == "system" and e.get("subtype") == "init"), (None, {}))
    result = next(((t, e) for t, e in events if e.get("type") == "result"), (None, {}))
    return {"init_s": init[0], "first_tool_s": next((t for t, e in events if e.get("type") == "assistant" and uses(e)), None),
            "result_s": result[0], "exit": next((e["text"] for _, e in events if e["type"] == "exit"), None),
            "tools": [c.get("name") for _, e in events if e.get("type") == "assistant" for c in uses(e)],
            "model": init[1].get("model"), "mcp_servers": init[1].get("mcp_servers"),
            "turns": result[1].get("num_turns"), "duration_ms": result[1].get("duration_ms"),
            "duration_api_ms": result[1].get("duration_api_ms"), "cost_usd": result[1].get("total_cost_usd"),
            "is_error": result[1].get("is_error"), "subtype": result[1].get("subtype"),
            "reply": (result[1].get("result") or "")[:300]}


def spread(values):
    values = [v for v in values if v is not None]
    return {"median": round(statistics.median(values), 3), "min": round(min(values), 3), "max": round(max(values), 3),
            "n": len(values)} if values else None


runs = []
for n, variant in enumerate(["kin", "own"] * RUNS, 1):
    server = serve()
    log = M / f"run{n}.log"
    env = {**BASE, "KIN_TOKEN": token, "XDG_CONFIG_HOME": str(M / f"config-{variant}"),
           "XDG_STATE_HOME": str(M / f"state-{n}"), "XDG_CACHE_HOME": str(M / f"cache-{n}"), "KIN_MEASURE_LOG": str(log)}
    start = time.time()
    r = subprocess.run([KIN, "tell", SENTENCE, "--json"], env=env, capture_output=True, text=True, timeout=300)
    wall = time.time() - start
    sanne = (M / "data/Kin/people/sanne-bakker.md").read_text()
    server.terminate()
    server.wait()
    try:
        job = json.loads(r.stdout)
    except json.JSONDecodeError:
        job = {"stdout": r.stdout[:300]}
    run = {"n": n, "variant": variant, "wall_s": round(wall, 2), "exit": r.returncode, "stderr": r.stderr[-300:],
           "job": {k: job[k] for k in ("status", "outcome", "writes", "reply", "stdout") if k in job},
           "sanne_has_quote": "quote for 40 seats" in sanne, **(stream(log) if log.exists() else {})}
    runs.append(run)
    if log.exists():
        shutil.copy(log, out / log.name)
    print(json.dumps({k: run.get(k) for k in ("n", "variant", "wall_s", "init_s", "first_tool_s", "result_s", "turns")}
                     | {"outcome": run["job"].get("outcome")}), flush=True)

server = serve()
cli_env = {**BASE, "KIN_TOKEN": token, "XDG_CONFIG_HOME": str(M / "config-kin"), "XDG_CACHE_HOME": str(M / "cache-rec")}
cli, http = [], []
for i in range(20):
    payload = json.dumps({"who": "Sanne", "entry": {"type": "note", "text": f"Timing note {i}."},
                          "source": {"kind": "typed", "quote": f"timing note {i}"}})
    t = time.time()
    subprocess.run([KIN, "record", "-", "--json"], input=payload, env=cli_env, check=True, capture_output=True, text=True)
    cli.append((time.time() - t) * 1000)
    body = json.dumps({"who": "Yara", "entry": {"type": "note", "text": f"Timing note {i}."},
                       "source": {"kind": "typed", "quote": f"http timing note {i}"}}).encode()
    req = urllib.request.Request(URL + "/api/record", body, {"Authorization": "Bearer " + token, "Content-Type": "application/json"})
    t = time.time()
    with urllib.request.urlopen(req) as resp:
        assert json.loads(resp.read())["status"] == "applied"
    http.append((time.time() - t) * 1000)
server.terminate()
server.wait()

version = None
if pathlib.Path(AGENT).name == "claude":
    version = subprocess.run([AGENT, "--version"], env=BASE, stdin=subprocess.DEVNULL, capture_output=True,
                             text=True, timeout=30).stdout.strip()
summary = {v: {k: spread([r.get(k) for r in runs if r["variant"] == v]) for k in ("wall_s", "init_s", "first_tool_s", "result_s")}
           | {"outcomes": [r["job"].get("outcome") for r in runs if r["variant"] == v]} for v in ("kin", "own")}
results = {"claude_version": version, "sentence": SENTENCE, "summary": summary, "record_cli_ms": spread(cli),
           "record_http_ms": spread(http), "runs": runs}
(out / "results.json").write_text(json.dumps(results, indent=2, ensure_ascii=False))
shutil.rmtree(M)
print(json.dumps({"summary": summary, "record_cli_ms": results["record_cli_ms"], "record_http_ms": results["record_http_ms"]}))
print(f"Written to {out}", file=sys.stderr)
