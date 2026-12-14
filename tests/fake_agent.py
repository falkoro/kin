#!/usr/bin/env python3
"""Stands in for `claude -p` in the tests: reads --mcp-config, speaks MCP to
Kin over stdio or HTTP, reads the sentence on stdin, and prints stream-json
events the way Claude Code does. FAKE_MODE picks what it does; FAKE_DIR, when
set, gets a marker per run, its argv, and start and end times."""

import json
import os
import subprocess
import sys
import time
import urllib.request


class Stdio:
    def __init__(self, server):
        self.proc = subprocess.Popen([server["command"], *server.get("args", [])], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True)

    def rpc(self, message):
        self.proc.stdin.write(json.dumps(message) + "\n")
        self.proc.stdin.flush()
        return json.loads(self.proc.stdout.readline()) if "id" in message else None

    def close(self):
        self.proc.stdin.close()
        self.proc.wait(5)


class Http:
    def __init__(self, server):
        self.url, self.headers, self.session = server["url"], dict(server.get("headers", {})), None

    def rpc(self, message):
        headers = {**self.headers, "Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
        if self.session:
            headers["Mcp-Session-Id"] = self.session
        request = urllib.request.Request(self.url, json.dumps(message).encode(), headers, method="POST")
        with urllib.request.urlopen(request, timeout=10) as response:
            self.session = response.headers.get("Mcp-Session-Id") or self.session
            body = response.read()
        return json.loads(body) if "id" in message and body else None

    def close(self):
        pass


def emit(event):
    print(json.dumps(event), flush=True)


def main():
    argv = sys.argv[1:]
    mode = os.environ.get("FAKE_MODE", "applied")
    log = os.environ.get("FAKE_DIR")
    if log:
        with open(os.path.join(log, f"argv-{os.getpid()}.json"), "w") as f:
            json.dump(argv, f)
        with open(os.path.join(log, "times.log"), "a") as f:
            f.write(f"start {time.time()}\n")

    path = argv[argv.index("--mcp-config") + 1]
    if log:
        with open(os.path.join(log, "config-mode"), "w") as f:
            f.write(oct(os.stat(path).st_mode & 0o777))
    config = json.load(open(path))["mcpServers"]["kin"]
    sentence = sys.stdin.read()
    kin = Http(config) if config.get("type") == "http" else Stdio(config)
    kin.rpc({"jsonrpc": "2.0", "id": 1, "method": "initialize",
             "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "fake-agent", "version": "1"}}})
    kin.rpc({"jsonrpc": "2.0", "method": "notifications/initialized"})
    emit({"type": "system", "subtype": "init", "model": "fake", "tools": ["mcp__kin__record"]})

    def record():
        call = {"who": "Sanne", "entry": {"type": "coffee", "text": "Wants a quote for 40 seats."}}
        emit({"type": "assistant", "message": {"content": [{"type": "tool_use", "name": "mcp__kin__record", "input": call}]}})
        return kin.rpc({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": "record", "arguments": call}})

    def result(text, error=False):
        emit({"type": "result", "subtype": "error_during_execution" if error else "success", "is_error": error,
              "result": text, "num_turns": 2})

    code = 0
    if mode == "slow":
        time.sleep(float(os.environ.get("FAKE_SLEEP", "1")))
    if mode in ("applied", "slow"):
        record()
        result("Filed a coffee with Sanne.")
    elif mode == "asked":
        result("Which Jan: Jan Smit or Jan de Vries?")
    elif mode == "not_logged_in":
        result("Not logged in · Please run /login", True)
        code = 1
    elif mode == "rate_limited":
        result("API Error: 429 rate limit reached", True)
        code = 1
    elif mode == "partial":
        record()
        result("Something went wrong after the first write.", True)
        code = 1
    elif mode == "silent":
        code = 1
    elif mode == "check":
        # Read only: what a deployed server offers and what is due, for a smoke test.
        tools = kin.rpc({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})["result"]["tools"]
        due = kin.rpc({"jsonrpc": "2.0", "id": 3, "method": "tools/call", "params": {"name": "list_due", "arguments": {}}})
        result(json.dumps({"tools": [t["name"] for t in tools], "list_due": due["result"]}))
    kin.close()
    if log:
        with open(os.path.join(log, "times.log"), "a") as f:
            f.write(f"end {time.time()}\n")
    sys.exit(code)


main()
