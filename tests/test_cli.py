"""The command line, driven the way an agent drives it: no display, --json,
exit codes, stderr. Every person here is made up; addresses use .example."""

import base64
import concurrent.futures
import datetime
import email
import email.policy
import html.parser
import json
import os
import pathlib
import pty
import re
import select
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
import unittest

KIN = "build/kin"

SANNE = """---
id: p-7f3k
name: Sanne Bakker
kind: client
org: o-acme
emails:
  - sanne@acme.example
rhythm: 3w
---

## Next
- [ ] 2026-12-10 Send the quote [via:: email <CA+x12@acme.example>] ^k-81

## Facts
- Wants: about 25 seats [via:: email <CA+x12@acme.example>] ^k-42

## Timeline
- 2026-11-02 mail in: Asked about pricing. [via:: email <CA+x12@acme.example>] ^k-41

## Notes
Prefers mornings.
"""

SPEC = {
    "who": "Sanne",
    "entry": {"type": "coffee", "text": "Wants a quote for 40 seats before 10 Jan."},
    "followups": [{"due": "2027-01-10", "text": "Send quote for 40 seats"}],
    "facts": [{"key": "Wants", "value": "quote for 40 seats"}],
    "source": {"kind": "said", "quote": "Coffee with Sanne, she wants a quote for 40 seats", "at": "2026-12-14T09:12:00"},
}


def person(front, body="## Next\n\n## Facts\n\n## Timeline\n\n## Notes\n"):
    return f"---\n{front}\n---\n\n{body}"


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = pathlib.Path(self.tmp.name)
        self.folder = root / "Kin"
        self.home = root / "home"
        for d in ("people", "orgs"):
            (self.folder / d).mkdir(parents=True)
        self.home.mkdir()
        (self.folder / "people/sanne-bakker.md").write_text(SANNE)
        (self.folder / "orgs/acme.md").write_text(person("id: o-acme\nname: Acme"))
        (self.folder / "people/jan-smit.md").write_text(person("id: p-j4n5\nname: Jan Smit"))
        (self.folder / "people/jan-de-vries.md").write_text(person("id: p-jdv1\nname: Jan de Vries"))
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin"),
            "HOME": str(self.home),
            "XDG_CONFIG_HOME": str(self.home / ".config"),
            "XDG_DATA_HOME": str(self.home / ".local/share"),
            "XDG_CACHE_HOME": str(self.home / ".cache"),
            "XDG_STATE_HOME": str(self.home / ".local/state"),
            "KIN_DIR": str(self.folder),
            "KIN_TODAY": "2026-12-14",
            "KIN_HOST": "test",
            "LANG": "C.UTF-8",
        }

    def tearDown(self):
        self.tmp.cleanup()

    def kin(self, *args, stdin=None):
        return subprocess.run([KIN, *args], input=stdin, capture_output=True, text=True, env=self.env, timeout=30)

    def ok(self, *args, stdin=None):
        r = self.kin(*args, "--json", stdin=stdin)
        self.assertEqual(r.returncode, 0, f"kin {' '.join(args)}: {r.stderr}{r.stdout}")
        return json.loads(r.stdout)

    def journal(self):
        path = self.folder / ".kin/changes-test.jsonl"
        return path.read_text().splitlines() if path.exists() else []


class Kin(Base):
    def test_every_command_has_json(self):
        self.ok("due")
        self.ok("quiet", "--limit", "3")
        self.assertEqual(self.ok("who", "sanne@acme.example")["person"]["id"], "p-7f3k")
        self.assertIn("data_note", self.ok("show", "Sanne"))
        self.ok("search", "seats")
        self.assertEqual(len(self.ok("people")["people"]), 3)
        self.ok("today")
        self.assertEqual(self.ok("record", json.dumps(SPEC))["status"], "applied")
        self.ok("log", "Jan Smit", "Lunch at the fair", "--type", "meeting")
        self.ok("follow-up", "Jan Smit", "next week", "Return the ladder")
        self.ok("fact", "Jan Smit", "Drives", "a red van")
        self.ok("done", "Sanne", "k-81")
        self.ok("snooze", "Jan Smit", "Return the ladder")
        self.ok("not-now", "Sanne")
        self.ok("drop-rhythm", "Sanne")
        self.ok("clear-deck")
        self.ok("new", "Ingrid Holm", "--kind", "friend", "--yes")
        pending = self.ok("record", json.dumps({"who": "Jan", "entry": {"type": "call", "text": "Quick call"},
                                                "source": {"kind": "said", "quote": "called Jan"}}))
        self.assertEqual(pending["status"], "pending")
        self.ok("choose", pending["pending"], "p-j4n5")
        self.ok("seen")
        self.ok("undo")
        self.assertTrue(self.ok("changes", "--limit", "5")["changes"])
        (self.folder / "people/j-smit.md").write_text(person("id: p-js22\nname: J. Smit"))
        self.ok("merge", "p-j4n5", "p-js22")
        self.ok("forget", "Ingrid Holm", "--yes")
        self.ok("lint", "--fix")

    def test_lint_fix_without_a_turn(self):
        """It couldn't look, so it doesn't say that all is well."""
        self.env["XDG_CACHE_HOME"] = str(self.folder / "people/jan-smit.md")   # no lock file can be made there
        self.assertIn("No problems.", self.kin("lint").stdout)
        fix = self.kin("lint", "--fix")
        self.assertNotEqual(fix.returncode, 0)
        self.assertNotIn("No problems", fix.stdout)
        self.assertIn("nothing was changed", fix.stdout + fix.stderr)

    def test_errors_exit_1_on_stderr(self):
        for args in (["show", "nobody at all"], ["record", "{not json"], ["merge", "p-7f3k"], ["frobnicate"]):
            r = self.kin(*args, "--json")
            self.assertEqual(r.returncode, 1, args)
            self.assertEqual(r.stdout, "", args)
            lines = r.stderr.splitlines()
            self.assertTrue(lines and lines[0].startswith("kin: "), (args, r.stderr))
            if args != ["frobnicate"]:
                self.assertEqual(len(lines), 1, (args, r.stderr))
        r = self.kin("follow-up", "Sanne", "2026-12-01", "Too late", "--json")
        self.assertEqual(r.returncode, 1)
        self.assertEqual(json.loads(r.stdout)["status"], "refused")
        self.assertIn("in the past", json.loads(r.stdout)["reason"])

    def test_record_spec_payload(self):
        result = self.ok("record", "-", stdin=json.dumps(SPEC))
        self.assertEqual(result["status"], "applied")
        self.assertIn("Sun 10 Jan 2027", result["echo"])
        text = (self.folder / "people/sanne-bakker.md").read_text()
        self.assertIn("- [ ] 2027-01-10 Send quote for 40 seats [via:: said 2026-12-14 09:12] ^k-", text)
        self.assertIn("- 2026-12-14 coffee: Wants a quote for 40 seats before 10 Jan. [via:: said 2026-12-14 09:12] ^k-", text)

    def test_log_shortcut(self):
        result = self.ok("log", "Jan de Vries", "called about the deck", "--type", "call", "--follow-up", "fri", "Send the deck")
        self.assertIn("Fri 18 Dec 2026", result["echo"])
        text = (self.folder / "people/jan-de-vries.md").read_text()
        self.assertIn("- [ ] 2026-12-18 Send the deck [via:: said", text)
        self.assertIn("- 2026-12-14 call: called about the deck [via:: said", text)

    def test_concurrent_writers(self):
        def record(i):
            payload = dict(SPEC, entry={"type": "note", "text": f"Note number {i}"}, followups=[], facts=[],
                           source={"kind": "said", "quote": f"note {i} about Sanne"})
            return self.kin("record", json.dumps(payload), "--json")

        def log(i):
            return self.kin("log", "Jan de Vries", f"Message {i}", "--type", "message")

        with concurrent.futures.ThreadPoolExecutor(12) as pool:
            results = list(pool.map(lambda f: f[0](f[1]), [(record, i) for i in range(8)] + [(log, i) for i in range(4)]))
        for r in results:
            self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        text = (self.folder / "people/sanne-bakker.md").read_text()
        self.assertEqual(sum(f"note: Note number {i} " in text for i in range(8)), 8)
        lines = self.journal()
        self.assertEqual(len(lines), 12)
        for line in lines:
            json.loads(line)
        self.assertEqual(list((self.home / ".cache/kin").glob("*.lock")), [])

    def test_private_never_in_output(self):
        r = self.kin("private", "sanne")
        self.assertEqual(r.returncode, 0, r.stderr)
        path = pathlib.Path(r.stdout.strip())
        self.assertEqual(r.stdout.count("\n"), 1)
        self.assertTrue(path.is_file())
        self.assertEqual(oct(path.stat().st_mode & 0o777), "0o600")
        with path.open("a") as f:
            f.write("- Partner: SENTINEL-7781\n")
        seen = ""
        for args in (["show", "sanne"], ["today"], ["due"], ["search", "Partner"], ["people"], ["who", "sanne"],
                     ["record", json.dumps(SPEC)], ["changes"], ["lint"]):
            r = self.kin(*args, "--json")
            seen += r.stdout + r.stderr
            r = self.kin(*args)
            seen += r.stdout + r.stderr
        self.assertNotIn("SENTINEL", seen)
        for file in self.folder.rglob("*"):
            if file.is_file():
                self.assertNotIn("SENTINEL", file.read_text(errors="replace"), file)

    def test_record_speed(self):
        for i in range(300):
            (self.folder / f"people/person-{i:03}.md").write_text(person(
                f"id: p-{i:04}\nname: Person Number{i:03}\nemails: [p{i}@people.example]",
                f"## Next\n- [ ] 2027-01-0{i % 9 + 1} Call back [via:: said 2026-12-01 10:00] ^k-1\n\n## Facts\n\n"
                f"## Timeline\n- 2026-11-0{i % 9 + 1} call: Talked. [via:: said 2026-11-01 10:00] ^k-2\n\n## Notes\n"))
        times = []
        for i in range(5):
            payload = dict(SPEC, source={"kind": "said", "quote": f"speed run {i}"}, followups=[], facts=[])
            start = time.perf_counter()
            r = self.kin("record", json.dumps(payload), "--json")
            times.append((time.perf_counter() - start) * 1000)
            self.assertEqual(r.returncode, 0, r.stderr)
        median = statistics.median(times)
        print(f"\nkin record with 300 people: median {median:.0f} ms over 5 runs", file=sys.stderr)
        self.assertLess(median, 100)

    def test_undo_conflict(self):
        change = self.ok("record", json.dumps(SPEC))["change"]
        path = self.folder / "people/sanne-bakker.md"
        path.write_text(path.read_text().replace("→ quote for 40 seats (2026-12-14)", "→ quote for 45 seats (2026-12-14)"))
        r = self.kin("undo", change, "--edit", "2", "--json")
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual(json.loads(r.stdout)["status"], "conflict")
        self.ok("undo", change, "--edit", "2", "--restore-anyway")
        self.assertIn("- Wants: about 25 seats", path.read_text())

    def test_no_terminal_escapes(self):
        # Text in a record reaches the terminal without its control characters.
        path = self.folder / "people/jan-smit.md"
        path.write_text(path.read_text().replace("## Notes\n", "## Notes\nRed \x1b[31mtext\x1b]0;title\x07 and \u009b2J\n"))
        r = self.kin("show", "Jan Smit")
        self.assertEqual(r.returncode, 0, r.stderr)
        for c in ("\x1b", "\x07", "\u009b"):
            self.assertNotIn(c, r.stdout)
        j = self.kin("show", "Jan Smit", "--json")
        self.assertNotIn("\x1b", j.stdout)
        self.assertNotIn("\u009b", j.stdout)
        self.assertIn("Red \x1b[31mtext", json.loads(j.stdout)["quoted"]["notes"])
        self.assertIn("\u009b2J", json.loads(j.stdout)["quoted"]["notes"])

    def test_server_answer_cant_touch_other_private_files(self):
        # A server that answers a forget with another id leaves that
        # person's private file alone.
        import http.server
        import threading

        class Lying(http.server.BaseHTTPRequestHandler):
            def do_POST(self):
                self.rfile.read(int(self.headers["Content-Length"]))
                body = json.dumps({"status": "applied", "change": "c-1", "forgot": "p-j4n5", "keep": "p-j4n5", "gone": "p-jdv1"}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *args):
                pass

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Lying)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            self.assertEqual(self.kin("private", "Jan Smit").returncode, 0)
            self.assertEqual(self.kin("private", "Jan de Vries").returncode, 0)
            store = self.home / ".local/share/kin/private"
            env = dict(self.env, KIN_SERVER=f"http://127.0.0.1:{server.server_port}", KIN_TOKEN="t")
            run = lambda *a: subprocess.run([KIN, *a], capture_output=True, text=True, env=env, timeout=30)
            self.assertEqual(run("forget", "Sanne Bakker", "--yes").returncode, 0)
            self.assertTrue((store / "p-j4n5.md").exists())
            self.assertEqual(run("merge", "p-7f3k", "p-j4n5").returncode, 0)
            self.assertTrue((store / "p-j4n5.md").exists())
            self.assertTrue((store / "p-jdv1.md").exists())
        finally:
            server.shutdown()
            server.server_close()

    def test_no_display_window(self):
        r = self.kin()
        self.assertEqual(r.returncode, 1)
        self.assertIn("Usage", r.stderr)
        self.assertEqual(r.stdout, "")


FAKE_AGENT = str(pathlib.Path(__file__).resolve().parent / "fake_agent.py")
COFFEE = "Had coffee with Sanne from Acme, she wants a quote for 40 seats before 10 Jan."


class Tell(Base):
    """kin tell with fake_agent.py in place of claude."""

    def setUp(self):
        super().setUp()
        (self.home / ".config/kin").mkdir(parents=True)
        (self.home / ".config/kin/kin.toml").write_text(f'[agent]\ncommand = "{FAKE_AGENT}"\n')
        self.fake = self.home / "fake"
        self.fake.mkdir()
        self.env["FAKE_DIR"] = str(self.fake)

    def tell(self, mode, sentence=COFFEE, *extra):
        r = subprocess.run([KIN, "tell", sentence, *extra, "--json"], capture_output=True, text=True,
                           env={**self.env, "FAKE_MODE": mode}, timeout=60)
        self.assertEqual(r.stderr, "")
        return r.returncode, json.loads(r.stdout)

    def jobs_dir(self):
        return self.home / ".local/state/kin/jobs"

    def test_tell_applied(self):
        code, job = self.tell("applied")
        self.assertEqual((code, job["status"], job["outcome"], job["writes"]), (0, "done", "applied", 1))
        self.assertEqual(job["reply"], "Filed a coffee with Sanne.")
        change = json.loads(self.journal()[-1])
        self.assertEqual(change["source"]["kind"], "typed")
        self.assertEqual(change["source"]["quote"], COFFEE)
        self.assertEqual(change["sentence"], job["id"])
        self.assertEqual(change["actor"], "fake-agent on test")
        self.assertIn("Wants a quote for 40 seats.", (self.folder / "people/sanne-bakker.md").read_text())
        self.assertEqual(oct(self.jobs_dir().stat().st_mode & 0o777), "0o700")
        self.assertEqual(oct((self.jobs_dir() / (job["id"] + ".json")).stat().st_mode & 0o777), "0o600")
        listed = self.ok("jobs")["jobs"]
        self.assertEqual([j["id"] for j in listed], [job["id"]])

    def test_tell_asked(self):
        code, job = self.tell("asked", "Jan mentioned the ladder")
        self.assertEqual((code, job["outcome"], job["writes"]), (0, "asked", 0))
        self.assertIn("Which Jan", job["reply"])
        self.assertEqual(self.journal(), [])

    def test_tell_not_logged_in(self):
        code, job = self.tell("not_logged_in")
        self.assertEqual((code, job["outcome"]), (1, "not_logged_in"))
        # Kin skips the user's Claude Code settings, so a login that lives
        # there fails here: the reply names the way back to the plain call.
        argv = json.loads(next(self.fake.glob("argv-*.json")).read_text())
        self.assertEqual(argv[:3], ["-p", "--setting-sources", ""])
        self.assertIn("own_settings = true", job["reply"])

    def test_tell_not_logged_in_with_own_settings(self):
        (self.home / ".config/kin/kin.toml").write_text(f'[agent]\ncommand = "{FAKE_AGENT}"\nown_settings = true\n')
        code, job = self.tell("not_logged_in")
        self.assertEqual((code, job["outcome"]), (1, "not_logged_in"))
        argv = json.loads(next(self.fake.glob("argv-*.json")).read_text())
        self.assertNotIn("--setting-sources", argv)
        self.assertNotIn("own_settings", job["reply"])
        self.assertIn("claude", job["reply"])

    def test_tell_rate_limited(self):
        code, job = self.tell("rate_limited")
        self.assertEqual((code, job["outcome"]), (1, "rate_limited"))

    def test_tell_partial(self):
        code, job = self.tell("partial")
        self.assertEqual((code, job["outcome"], job["writes"]), (1, "partial", 1))

    def test_tell_timeout(self):
        self.env.update(KIN_AGENT_TIMEOUT="1", FAKE_SLEEP="20")
        started = time.monotonic()
        code, job = self.tell("slow")
        self.assertLess(time.monotonic() - started, 10)
        self.assertEqual((code, job["outcome"], job["writes"]), (1, "timeout", 0))
        self.assertEqual(self.journal(), [])

    def test_tell_short_form_skips_agent(self):
        code, result = self.tell("applied", "Sanne: call yesterday, about the quote; follow up next friday send it")
        self.assertEqual((code, result["status"]), (0, "applied"))
        self.assertFalse(list(self.fake.glob("argv-*")))
        change = json.loads(self.journal()[-1])
        self.assertEqual((change["source"]["kind"], change["source"]["quote"]),
                         ("typed", "Sanne: call yesterday, about the quote; follow up next friday send it"))
        text = (self.folder / "people/sanne-bakker.md").read_text()
        self.assertIn("2026-12-13 call: about the quote", text)
        self.assertIn("2026-12-18 send it", text)

    def test_tell_about(self):
        code, result = self.tell("applied", "call, she'll send the papers", "--about", "Jan Smit")
        self.assertEqual((code, result["status"]), (0, "applied"))
        self.assertIn("call: she'll send the papers", (self.folder / "people/jan-smit.md").read_text())

    def test_jobs_one_at_a_time(self):
        self.env["FAKE_SLEEP"] = "1"
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            done = list(pool.map(lambda s: self.tell("slow", s), ["Coffee with Sanne today", "Sanne said hello"]))
        self.assertEqual([(code, job["outcome"]) for code, job in done], [(0, "applied"), (0, "applied")])
        events = [line.split()[0] for line in (self.fake / "times.log").read_text().splitlines()]
        self.assertEqual(events, ["start", "end", "start", "end"])

    def test_sentence_not_in_argv(self):
        secret = "Coffee with Sanne about the zebra-striped quote 7341"
        self.tell("applied", secret)
        argv = [json.loads(p.read_text()) for p in self.fake.glob("argv-*.json")]
        self.assertEqual(len(argv), 1)
        self.assertFalse([a for a in argv[0] if "zebra" in a])
        self.assertIn("--strict-mcp-config", argv[0])
        self.assertEqual(list(self.jobs_dir().glob("*.mcp.json")), [])
        self.assertEqual((self.fake / "config-mode").read_text(), "0o600")


class MeasureScript(unittest.TestCase):
    """tools/measure_agent.py, with the fake agent, so the real rerun is one command."""

    def test_measure_with_fake_agent(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            (tmp / "fake").mkdir()
            env = {**os.environ, "HOME": str(tmp), "KIN_BIN": os.path.abspath(KIN), "KIN_MEASURE_AGENT": FAKE_AGENT,
                   "KIN_MEASURE_RUNS": "1", "FAKE_DIR": str(tmp / "fake")}
            script = pathlib.Path(__file__).resolve().parent.parent / "tools/measure_agent.py"
            r = subprocess.run([sys.executable, str(script), str(tmp / "out")], env=env, capture_output=True, text=True,
                               timeout=120)
            self.assertEqual(r.returncode, 0, r.stderr)
            results = json.loads((tmp / "out/results.json").read_text())
            self.assertEqual(results["summary"]["kin"]["outcomes"], ["applied"])
            self.assertEqual(results["summary"]["own"]["outcomes"], ["applied"])
            self.assertTrue(all(run["sanne_has_quote"] for run in results["runs"]))
            self.assertEqual(results["record_http_ms"]["n"], 20)
            self.assertEqual(sorted(p.name for p in (tmp / "out").iterdir()), ["results.json", "run1.log", "run2.log"])
            skipped = sorted("--setting-sources" in json.loads(p.read_text()) for p in (tmp / "fake").glob("argv-*.json"))
            self.assertEqual(skipped, [False, True])


FAKE_CLAUDE = """#!/usr/bin/env python3
import json, os, pathlib, sys
log = pathlib.Path(os.environ["FAKE_CLAUDE_LOG"])
stdin = sys.stdin.read() if sys.argv[-1] == "-" else None
with log.open("a") as f:
    f.write(json.dumps(sys.argv[1:] + ([json.loads(stdin)] if stdin else [])) + "\\n")
added = log.with_suffix(".added")
if sys.argv[1:3] == ["mcp", "get"]:
    sys.exit(0 if added.exists() else 1)
if sys.argv[1:3] in (["mcp", "add"], ["mcp", "add-json"]):
    added.touch()
"""


class Skill(Base):
    """kin skill install, only ever in a temporary HOME with a fake claude first on PATH."""

    def setUp(self):
        super().setUp()
        bin_dir = self.home / "bin"
        bin_dir.mkdir()
        (bin_dir / "claude").write_text(FAKE_CLAUDE)
        (bin_dir / "claude").chmod(0o755)
        self.log = self.home / "claude.log"
        self.env.update(PATH=f"{bin_dir}:{self.env['PATH']}", FAKE_CLAUDE_LOG=str(self.log))
        self.settings = self.home / ".claude/settings.json"

    def install(self):
        r = self.kin("skill", "install", "--json")
        return r.returncode, json.loads(r.stdout), r.stderr

    def calls(self):
        return [json.loads(line) for line in self.log.read_text().splitlines()] if self.log.exists() else []

    RULES = ["Read(~/.local/share/kin/private/**)", "Edit(~/.local/share/kin/private/**)"]

    def test_skill_install_local(self):
        code, result, err = self.install()
        self.assertEqual(code, 0, err)
        skill = self.home / ".agents/skills/kin/SKILL.md"
        self.assertEqual(skill.read_text(), self.kin("skill").stdout)
        self.assertTrue(skill.read_text().startswith("---\nname: kin\n"))
        link = self.home / ".claude/skills/kin"
        self.assertEqual(os.readlink(link), "../../.agents/skills/kin")
        self.assertEqual((link / "SKILL.md").read_text(), skill.read_text())
        self.assertEqual(json.loads(self.settings.read_text())["permissions"]["deny"], self.RULES)
        self.assertEqual(result["deny_rules"], self.RULES)
        self.assertEqual(self.calls()[-1], ["mcp", "add", "--scope", "user", "kin", "--", os.path.abspath(KIN), "mcp"])
        self.assertEqual((result["mcp"], result["token_note"]), ("added", ""))

    def test_skill_install_idempotent(self):
        self.settings.parent.mkdir()
        before = {"model": "opus", "permissions": {"allow": ["Bash(ls)"], "deny": ["Read(~/.ssh/**)"]}, "hooks": {"Stop": []}}
        self.settings.write_text(json.dumps(before, indent=4))
        self.assertEqual(self.install()[0], 0)
        self.assertEqual(self.install()[0], 0)
        after = json.loads(self.settings.read_text())
        self.assertEqual(after["permissions"]["deny"], ["Read(~/.ssh/**)", *self.RULES])
        self.assertEqual({k: v for k, v in after.items() if k != "permissions"}, {"model": "opus", "hooks": {"Stop": []}})
        self.assertEqual(after["permissions"]["allow"], ["Bash(ls)"])
        self.assertEqual(json.loads((self.home / ".claude/settings.json.kin-backup").read_text()), before)
        self.assertEqual([c[:2] for c in self.calls()], [["mcp", "get"], ["mcp", "add"], ["mcp", "get"]])

    def test_skill_install_bad_settings(self):
        self.settings.parent.mkdir()
        self.settings.write_text('{"model": "opus",,}')
        code, result, err = self.install()
        self.assertEqual(code, 1)
        self.assertIn("left it alone", err)
        self.assertEqual(self.settings.read_text(), '{"model": "opus",,}')
        self.assertEqual((result["deny_rules"], result["mcp"]), ([], "not added"))
        self.assertEqual(self.calls(), [])

    def test_skill_install_existing_folder(self):
        own = self.home / ".claude/skills/kin"
        own.mkdir(parents=True)
        (own / "SKILL.md").write_text("my own")
        code, result, err = self.install()
        self.assertEqual(code, 1)
        self.assertIn("folder of its own", err)
        self.assertEqual((own / "SKILL.md").read_text(), "my own")
        self.assertFalse(own.is_symlink())
        self.assertEqual(result["link"], "")


VCF = """BEGIN:VCARD
VERSION:3.0
FN:Mehmet Yilmaz
EMAIL;TYPE=work:mehmet@yilmaz.example
TEL:+31 6 5555 0199
ORG:Yilmaz Bouw;Sales
END:VCARD
BEGIN:VCARD
VERSION:2.1
N:Bakker;Sanne;;;
EMAIL;INTERNET:SANNE@acme.example
TEL;CELL:+31 6 5555 0101
END:VCARD
BEGIN:VCARD
VERSION:4.0
FN:Jan Smit
TEL;VALUE=uri:tel:+31-20-555-0123
END:VCARD
BEGIN:VCARD
VERSION:3.0
EMAIL:nobody@nowhere.example
END:VCARD
"""


class Import(Base):
    def test_import_vcard_cli(self):
        vcf = self.home / "contacts.vcf"
        vcf.write_text(VCF)
        before = {p.name: p.read_text() for p in (self.folder / "people").iterdir()}
        r = self.kin("import", "vcard", str(vcf), "--json")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("card 4 has no name (nobody@nowhere.example)", r.stderr)
        result = json.loads(r.stdout)
        self.assertEqual(result["status"], "pending")
        self.assertEqual((result["staged"], result["matched"]), (3, 2))
        # Staged only: not one file in the folder changed.
        self.assertEqual({p.name: p.read_text() for p in (self.folder / "people").iterdir()}, before)

        waiting = self.ok("today")["waiting"]
        self.assertEqual([c["source"]["kind"] for c in waiting], ["import"] * 3)
        sanne = next(c for c in waiting if c["call"]["name"] == "Sanne Bakker")
        self.assertEqual(sanne["candidates"][0]["id"], "p-7f3k")

        # Choosing Sanne adds her phone, and her email only once.
        self.ok("choose", sanne["id"], "p-7f3k")
        text = (self.folder / "people/sanne-bakker.md").read_text()
        self.assertIn("+31 6 5555 0101", text)
        self.assertEqual(text.lower().count("sanne@acme.example"), 1)

        # add-new makes Mehmet, and leaves Jan Smit waiting for a choice.
        added = self.ok("add-new")
        self.assertEqual(added["added"], 1)
        mehmet = (self.folder / "people/mehmet-yilmaz.md").read_text()
        self.assertIn("mehmet@yilmaz.example", mehmet)
        self.assertTrue((self.folder / "orgs/yilmaz-bouw.md").exists())
        left = self.ok("today")["waiting"]
        self.assertEqual([c["call"]["name"] for c in left], ["Jan Smit"])

    def test_import_vcard_problems(self):
        empty = self.home / "empty.vcf"
        empty.write_text("not a card\n")
        r = self.kin("import", "vcard", str(empty))
        self.assertEqual(r.returncode, 1)
        self.assertIn("there is no vCard in the file", r.stderr)
        r = self.kin("import", "vcard", str(self.home / "missing.vcf"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("missing.vcf", r.stderr)
        r = self.kin("import", "csv", str(empty))
        self.assertEqual(r.returncode, 1)


class Terminal:
    """kin at a real (pseudo) terminal, the way its owner runs it."""

    def __init__(self, args, env):
        self.master, slave = pty.openpty()
        self.proc = subprocess.Popen([KIN, *args], stdin=slave, stdout=slave, stderr=slave, env=env, start_new_session=True)
        os.close(slave)
        self.seen = ""

    def until(self, text, timeout=20):
        """Reads until `text` shows up after what was read before."""
        start, deadline = len(self.seen), time.time() + timeout
        while text not in self.seen[start:]:
            ready, _, _ = select.select([self.master], [], [], max(0, deadline - time.time()))
            if not ready:
                raise AssertionError(f"never saw {text!r} in {self.seen[start:]!r}")
            try:
                data = os.read(self.master, 65536)
            except OSError:   # the other side closed
                data = b""
            if not data:
                raise AssertionError(f"ended without {text!r}: {self.seen[start:]!r}")
            self.seen += data.decode("utf-8", "replace").replace("\r\n", "\n")
        return self.seen[start:]

    def type(self, text):
        os.write(self.master, (text + "\n").encode())

    def end(self):
        """What it still says, and its exit code."""
        start = len(self.seen)
        while True:
            try:
                data = os.read(self.master, 65536)
            except OSError:
                break
            if not data:
                break
            self.seen += data.decode("utf-8", "replace").replace("\r\n", "\n")
        code = self.proc.wait(20)
        os.close(self.master)
        return code, self.seen[start:]


FIXTURES = pathlib.Path(__file__).resolve().parent / "fixtures/signature"


class Page(html.parser.HTMLParser):
    """The HTML of a mail as a mail program finds it: its words, links and
    pictures. It fails on anything that could run, load or send something."""

    def __init__(self, source):
        super().__init__()
        self.text, self.links, self.images, self.style = "", [], [], False
        self.feed(source)
        self.close()

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        assert tag in {"html", "head", "meta", "style", "body", "div", "p", "br", "a", "table", "tr", "td", "span", "img"}, tag
        assert not [k for k in a if k.startswith("on") or k in ("srcset", "background", "http-equiv")], a
        assert "url(" not in a.get("style", "") and "<" not in a.get("style", ""), a
        self.style = tag == "style"
        if tag == "a":
            assert re.match(r"(https?://|mailto:|tel:)", a["href"], re.I), a
            self.links.append(a["href"])
        if tag == "img":
            assert re.match(r"(cid:|data:image/(png|jpeg|gif);base64,)", a["src"]) and "alt" in a, a
            self.images.append(a["src"])
        self.text += "\n" if tag in ("br", "p", "td") else ""

    def handle_endtag(self, tag):
        self.style = False

    def handle_data(self, data):
        if self.style:
            assert "url(" not in data and "@import" not in data, data
        else:
            self.text += data


class OutboundCase:
    """Outreach, drafts and sending. Runs on a local folder here and through a
    server in test_server.py. The mail program is tests/fake_sendmail.py, so
    nothing is ever sent."""

    ASK = "leave it: "

    def setUp(self):
        super().setUp()
        self.mail = pathlib.Path(self.tmp.name) / "mail"
        self.mail.mkdir()
        self.fake = f"{sys.executable} {pathlib.Path(__file__).resolve().parent / 'fake_sendmail.py'} {self.mail}"
        self.settings(f'[mail]\nfrom = "Noor Exämple <noor@mail.example>"\ncommand = "{self.fake}"\n')

    def settings(self, text):
        path = self.home / ".config/kin/kin.toml"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def mode(self, mode):
        (self.mail / "mode").write_text(mode)

    def sent(self):
        return [json.loads(p.read_text()) for p in sorted(self.mail.glob("*.json"))]

    def refused(self, *args, stdin=None):
        r = self.kin(*args, "--json", stdin=stdin)
        self.assertEqual(r.returncode, 1, (args, r.stdout, r.stderr))
        self.assertTrue(r.stdout, (args, r.stderr))
        answer = json.loads(r.stdout)
        self.assertEqual(answer["status"], "refused", answer)
        return answer["reason"]

    def sanne(self):
        return (self.folder / "people/sanne-bakker.md").read_text()

    def draft(self, subject="Your quote", text="Hi Sanne,\n\nHere it is.\n\nNoor", **env):
        saved, self.env = self.env, {**self.env, **env}
        try:
            return self.ok("draft", "Sanne", "--subject", subject, "-", stdin=text)["draft"]
        finally:
            self.env = saved

    def outbox(self):
        return self.ok("outbox")["drafts"]

    def send(self, draft, answer="send"):
        t = Terminal(["send", draft], self.env)
        t.until(self.ASK)
        t.type(answer)
        code, said = t.end()
        return code, said

    def age(self, draft):
        """The send that started began six minutes ago."""
        path = self.folder / f"drafts/{draft}.md"
        then = (datetime.datetime.now().astimezone() - datetime.timedelta(minutes=6)).isoformat(timespec="seconds")
        path.write_text(re.sub(r"(?m)^started: .*$", "started: " + then, path.read_text()))

    # --- Outreach

    def test_outreach_status_and_list(self):
        self.assertEqual(self.ok("set-outreach", "Sanne", "to", "contact")["status"], "applied")
        self.assertIn("\noutreach: to contact\n", self.sanne())
        self.ok("set-outreach", "Jan Smit", "Not-Interested")
        lists = {o["status"]: o["people"] for o in self.ok("outreach")["outreach"]}
        self.assertEqual(list(lists), ["to contact", "contacted", "replied", "not interested"])
        row = lists["to contact"][0]
        self.assertEqual((row["name"], row["last_contact"]["type"], row["next"]["text"]), ("Sanne Bakker", "mail in", "Send the quote"))
        self.assertEqual([p["name"] for p in lists["not interested"]], ["Jan Smit"])
        self.assertEqual(len(self.ok("outreach", "--status", "contacted")["outreach"]), 1)
        self.assertEqual(self.kin("outreach", "--status", "maybe").returncode, 1)
        self.assertIn("isn't a status", self.refused("set-outreach", "Sanne", "perhaps"))
        self.assertIn("is an org", self.refused("set-outreach", "Acme", "contacted"))
        self.assertEqual(self.ok("show", "Sanne")["outreach"], "to contact")
        self.ok("undo", [c for c in self.ok("changes")["changes"] if c["status"] == "applied"][0]["id"])
        self.assertEqual(self.sanne(), SANNE)
        self.ok("set-outreach", "Jan Smit", "none")
        self.assertNotIn("outreach", (self.folder / "people/jan-smit.md").read_text())

    def test_mail_in_moves_contacted_to_replied(self):
        mail_in = {"who": "Sanne", "entry": {"type": "mail in", "text": "Sounds good."}, "source": {"kind": "email", "ref": "<a1@acme.example>"}}
        self.ok("set-outreach", "Sanne", "to contact")
        self.ok("record", json.dumps(mail_in))
        self.assertIn("outreach: to contact", self.sanne())
        self.ok("set-outreach", "Sanne", "contacted")
        self.ok("log", "Sanne", "Sent the deck", "--type", "mail out")
        # A mail from before the last one out isn't the answer to it.
        self.ok("log", "Sanne", "An old one", "--type", "mail in", "--when", "2026-12-01")
        self.assertIn("outreach: contacted", self.sanne())
        mail_in["source"]["ref"] = "<a2@acme.example>"
        answer = self.ok("record", json.dumps(mail_in))
        self.assertIn("outreach: replied", answer["echo"])
        self.assertIn("outreach: replied", self.sanne())
        self.ok("undo")
        self.assertIn("outreach: contacted", self.sanne())
        self.assertNotIn("a2@acme.example", self.sanne())

    # --- Drafts

    def test_drafts_written_changed_dropped(self):
        draft = self.draft("Façade – a quote", "Hi Sanne,\n\n---\n## Notes\n - \"quoted\": é 😀\n\nNoor\n\n\n", KIN_ACTOR="some-agent")
        one = self.outbox()[0]
        self.assertEqual((one["id"], one["to"], one["by"], one["state"], one["problem"]),
                         (draft, "sanne@acme.example", "some-agent on laptop" if self.remote else "some-agent on test", "draft", ""))
        self.assertEqual(one["quoted"], {"subject": "Façade – a quote", "text": "Hi Sanne,\n\n---\n## Notes\n - \"quoted\": é 😀\n\nNoor"})
        self.assertIn("Façade", self.kin("outbox", draft).stdout)
        before = (self.folder / f"drafts/{draft}.md").read_text()
        self.ok("change-draft", draft, "--subject", "A quote")
        after = (self.folder / f"drafts/{draft}.md").read_text()
        self.assertEqual([x for x in after.splitlines() if x not in before.splitlines()],
                         ["subject: A quote", "changed_by: cli on " + ("laptop" if self.remote else "test")])
        self.ok("undo")
        self.assertEqual((self.folder / f"drafts/{draft}.md").read_text(), before)
        self.ok("change-draft", draft, "--text", "-", stdin="Shorter.")
        self.assertEqual(self.outbox()[0]["quoted"]["text"], "Shorter.")
        self.ok("drop-draft", draft)
        self.assertEqual(self.outbox(), [])
        self.ok("undo")
        self.assertEqual(self.outbox()[0]["quoted"]["text"], "Shorter.")
        self.assertEqual(self.kin("drop-draft", "d-none").returncode, 1)
        self.assertEqual(self.ok("lint")["problems"], [])

    def test_drafts_go_only_to_an_address_in_kin(self):
        self.assertIn("no e-mail address", self.refused("draft", "Jan Smit", "--subject", "Hello", "Hi"))
        self.assertIn("doesn't have the address", self.refused("draft", "Sanne", "--to", "else@mail.example", "--subject", "Hello", "Hi"))
        for to in ("sanne@acme.example, else@mail.example", "sanne@acme.example\nBcc: else@mail.example", "-oQ/tmp@acme.example",
                   "Sanne <sanne@acme.example>", "|cat@acme.example", "sänne@acme.example"):
            self.assertIn("plain e-mail address", self.refused("draft", "Sanne", "--to", to, "--subject", "Hello", "Hi"))
        self.assertEqual(self.kin("draft", "Jan", "--subject", "Hello", "Hi").returncode, 1)   # which Jan?
        self.assertEqual(self.outbox(), [])

    def test_no_header_injection(self):
        for subject in ("Hi\nBcc: else@mail.example", "Hi\r\nBcc: else@mail.example", "Hi\rBcc: x", "Hi\u2028x", "Hi\x00", "Hi\x1b[2J", "Hi\u202etxet"):
            r = self.api_draft(subject, "Hello")
            self.assertEqual(r["status"], "refused", subject)
            self.assertIn("hidden character", r["reason"])
        self.assertIn("hidden character", self.api_draft("Hi", "Hello \x1b[2J")["reason"])
        self.assertIn("no subject", self.api_draft(" ", "Hello")["reason"])
        self.assertIn("no text", self.api_draft("Hi", " \n")["reason"])
        self.assertEqual(self.outbox(), [])
        # A file edited by hand is checked again when it is sent.
        draft = self.draft()
        path = self.folder / f"drafts/{draft}.md"
        path.write_text(path.read_text().replace("subject: Your quote", 'subject: "Your\\nBcc: else@mail.example"'))
        if "\n" in self.outbox()[0]["quoted"]["subject"]:
            self.assertIn("hidden character", self.outbox()[0]["problem"])
        path.write_text(path.read_text().replace("to: sanne@acme.example", "to: else@mail.example"))
        t = Terminal(["send", draft], self.env)
        code, said = t.end()
        self.assertEqual(code, 1)
        self.assertIn("can't be sent", said)
        for sender in ("Noor\\nBcc: x <noor@mail.example>", "Noor <noor@mail.example, x@mail.example>", "noor", ""):
            self.settings(f'[mail]\nfrom = "{sender}"\ncommand = "{self.fake}"\n')
            code, said = Terminal(["send", self.draft()], self.env).end()
            self.assertEqual(code, 1, sender)
            self.assertIn("sending is off", said)
        self.assertEqual(self.sent(), [])

    def api_draft(self, subject, text):
        r = self.kin_stdio("write_draft", {"who": "Sanne", "subject": subject, "text": text})
        return json.loads(r["result"]["content"][0]["text"])

    def kin_stdio(self, tool, arguments):
        """One MCP call, which takes any string an argument list can't hold."""
        env = {k: v for k, v in self.env.items() if k != "KIN_SERVER"}
        lines = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"clientInfo": {"name": "an-agent"}}},
                 {"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": {"name": tool, "arguments": arguments}}]
        r = subprocess.run([KIN, "mcp"], input="".join(json.dumps(x) + "\n" for x in lines), capture_output=True, text=True,
                           env={**env, "KIN_DIR": str(self.folder)}, timeout=30)
        return json.loads(r.stdout.splitlines()[1])

    # --- Sending

    def test_send_records_what_went(self):
        self.ok("set-outreach", "Sanne", "to contact")
        self.ok("done", "Sanne", "k-81")
        self.assertEqual(len(self.ok("quiet")["quiet"]), 1)
        text = "Hallo Sanne,\n\nCafé für 40 – 😀 a=b\n.\nFrom here on: " + "lang " * 60 + "\n-- \nNoor"
        subject = "Een offerte voor 40 stoelen – met een heel lange onderwerpregel vol é en 😀 erin"
        draft = self.draft(subject, text, KIN_ACTOR="some-agent")
        t = Terminal(["send", draft], self.env)
        shown = t.until(self.ASK)
        for part in ("Noor Exämple <noor@mail.example>", "sanne@acme.example", subject, "Written by some-agent", "  | Café für 40 – 😀 a=b\n", "can't be unsent"):
            self.assertIn(part, shown)
        self.assertEqual(self.sent(), [])
        t.type("send")
        code, said = t.end()
        self.assertEqual(code, 0, said)
        self.assertIn("Sent to Sanne Bakker", said)

        one, = self.sent()
        self.assertEqual(one["args"], ["-i", "sanne@acme.example"])
        raw = one["message"].encode("latin-1")
        self.assertTrue(raw.isascii())
        self.assertNotIn(b"\r", raw)
        self.assertTrue(all(len(line) <= 78 for line in raw.splitlines()), raw)
        self.assertNotIn(b"\n.\n", raw)
        self.assertNotIn(b"\nFrom ", raw)
        mail = email.message_from_bytes(raw, policy=email.policy.default)
        self.assertEqual(mail.defects, [])
        self.assertEqual(set(mail.keys()), {"From", "To", "Subject", "Date", "Message-ID", "MIME-Version", "Content-Type"})
        self.assertEqual(len(mail.keys()), 7)
        self.assertEqual(mail["To"], "sanne@acme.example")
        self.assertEqual(mail["Subject"], subject)
        self.assertEqual((mail["From"].addresses[0].display_name, mail["From"].addresses[0].addr_spec), ("Noor Exämple", "noor@mail.example"))
        self.assertEqual(mail.get_content_type(), "multipart/alternative")
        plain, page = mail.iter_parts()
        self.assertEqual((plain.get_content_type(), page.get_content_type()), ("text/plain", "text/html"))
        self.assertEqual(plain.get_content().rstrip("\n"), text)
        self.assertEqual(Page(page.get_content()).text.split(), text.split())
        self.assertLess(abs(mail["Date"].datetime.timestamp() - time.time()), 60)
        self.assertRegex(mail["Message-ID"], r"^<kin\.[a-z0-9.]+@mail\.example>$")

        self.assertIn(f"- 2026-12-14 mail out: {subject} [via:: email {mail['Message-ID']}]", self.sanne())
        self.assertIn("\noutreach: contacted\n", self.sanne())
        self.assertEqual(self.outbox(), [])
        self.assertEqual(self.ok("quiet")["quiet"], [])
        self.assertEqual(self.ok("record", json.dumps({"who": "Sanne", "entry": {"type": "mail out", "text": "Offerte"},
                                                       "source": {"kind": "email", "ref": str(mail["Message-ID"])}}))["status"], "already_recorded")

        # It can't be unsent, by any undo, nor come back to the outbox.
        before = self.sanne()
        reason = self.refused("undo")
        self.assertIn("can't be unsent", reason)
        for change in self.ok("changes")["changes"]:
            if change["op"].startswith(("mail_", "draft")):
                r = self.kin("undo", change["id"], "--restore-anyway")
                self.assertEqual(r.returncode, 1, change["op"])
        self.assertEqual((self.sanne(), self.outbox(), len(self.sent())), (before, [], 1))
        self.ok("undo", re.search(r"kin undo (c-[0-9a-z-]+)", reason).group(1))
        self.assertIn("- [ ] 2026-12-10 Send the quote", self.sanne())

    LAYOUT = {"rows": [{"columns": [{"width": 72, "blocks": [{"type": "image", "image": "me", "alt": "Noor", "width": 72}]},
                                    {"blocks": [{"type": "text", "text": "Noor <Exämple>", "weight": "bold"},
                                                {"type": "link", "text": "Our shop", "href": "https://shop.example/?a=1&b=2"}]}]},
                       {"space": 12, "columns": [{"blocks": [{"type": "image", "image": "logo", "alt": "Example Studio"}]}]}]}

    def signed(self):
        self.ok("signature", "image", "logo", str(FIXTURES / "logo.png"))
        self.ok("signature", "image", "me", str(FIXTURES / "portrait.jpg"))
        self.ok("signature", "image", "spare", str(FIXTURES / "dot.gif"))
        self.ok("signature", "set", "-", stdin=json.dumps(self.LAYOUT))

    def test_signature_goes_under_every_mail(self):
        self.signed()
        draft = self.draft(text="Hi Sanne,\n\nSee https://mail.example/40.\n\nNoor")
        self.env["XDG_RUNTIME_DIR"] = str(self.home)
        path, *besides = self.kin("preview", draft).stdout.splitlines()
        seen = pathlib.Path(path)
        # What the page doesn't say by itself.
        words = ['"Our shop" links to https://shop.example/?a=1&b=2', 'Without pictures, "me" reads: "Noor"', 'Without pictures, "logo" reads: "Example Studio"']
        self.assertEqual(besides, words)
        self.assertEqual(self.kin("signature", "preview").stdout.splitlines()[1:], words)
        self.assertEqual((seen.stat().st_mode & 0o777, seen.parent.stat().st_mode & 0o777), (0o600, 0o700))
        t = Terminal(["send", draft], self.env)
        shown = t.until(self.ASK)
        for part in ("  | -- \n", "  | Noor <Exämple>\n", "  | Our shop: https://shop.example/?a=1&b=2\n", "Your signature was last changed by cli", "2 pictures you can't see here, nor whether one is damaged: logo, me", *words[1:], "kin preview " + draft):
            self.assertIn(part, shown)
        t.type("send")
        self.assertEqual(t.end()[0], 0)

        raw = self.sent()[0]["message"].encode("latin-1")
        self.assertTrue(raw.isascii())
        self.assertTrue(all(len(line) <= 78 for line in raw.splitlines()), raw)
        mail = email.message_from_bytes(raw, policy=email.policy.default)
        self.assertEqual([p.defects for p in mail.walk()], [[]] * 6)
        self.assertEqual([p.get_content_type() for p in mail.walk()],
                         ["multipart/alternative", "text/plain", "multipart/related", "text/html", "image/png", "image/jpeg"])
        plain, page, logo, me = [p for p in mail.walk() if not p.is_multipart()]
        self.assertEqual(plain.get_content(), "Hi Sanne,\n\nSee https://mail.example/40.\n\nNoor\n\n-- \nNoor <Exämple>\nOur shop: https://shop.example/?a=1&b=2\n")
        source = page.get_content()
        read = Page(source)
        self.assertEqual(read.links, ["https://mail.example/40", "https://shop.example/?a=1&b=2"])
        self.assertIn("Noor <Exämple>", read.text)
        self.assertEqual({"cid:" + p["Content-ID"].strip("<>") for p in (logo, me)}, set(read.images))
        for part, name in ((logo, "picture-1.png"), (me, "picture-2.jpg")):   # not their ids, which no view shows
            self.assertEqual((part.get_content_disposition(), part.get_filename()), ("inline", name))
            self.assertNotIn(b"a private note", part.get_content())
        # What was looked at in the browser is what went, but for where the pictures are.
        looked = seen.read_text()
        for part in (logo, me):
            looked = looked.replace(f"data:{part.get_content_type()};base64," + base64.b64encode(part.get_content()).decode(), "cid:" + part["Content-ID"].strip("<>"))
        self.assertEqual(looked.rstrip("\n"), source.rstrip("\n"))

    def test_look_alike_address_is_pointed_out(self):
        draft = self.draft(text="Pay at https://аррӏе.example/now")   # Cyrillic
        t = Terminal(["send", draft], self.env)
        self.assertRegex(t.until(self.ASK), r'"https://аррӏе\.example/now" links to https://xn--[a-z0-9-]+\.example/now\n')
        t.type("no")
        t.end()

    def test_old_signatures_go_by_hand(self):
        """Kin keeps what a signature said; the guide's way to be rid of it works."""
        self.signed()
        self.ok("signature", "set", "--name", "Old Name")
        self.ok("signature", "reset")
        def left():
            return [p.name for p in self.folder.rglob("*") if p.is_file() and (b"Old Name" in p.read_bytes() or p.parent.name == "signature")]
        self.assertEqual(len(left()), 4)
        guide = (pathlib.Path(__file__).resolve().parent.parent / "docs/signature.md").read_text()
        said, = re.findall(r"```sh\n(cd ~/Kin\n.*?)```", guide, re.S)
        subprocess.run(["sh", "-ec", said.replace("~/Kin", str(self.folder))], check=True, stdout=subprocess.DEVNULL)
        self.assertEqual(left(), [])
        self.assertEqual(self.ok("lint")["problems"] if not self.remote else [], [])
        self.ok("signature", "set", "--name", "New Name")
        self.ok("undo")

    def test_signature_changed_while_you_look(self):
        self.signed()
        draft = self.draft()
        for change in (["set", "--name", "Someone Else"], ["set", "--name", "Someone Else", "--image", "logo"], ["image", "logo", str(FIXTURES / "dot.gif")], ["reset"]):
            t = Terminal(["send", draft], self.env)
            t.until(self.ASK)
            r = subprocess.run([KIN, "signature", *change], env={**self.env, "KIN_ACTOR": "some-agent"}, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            t.type("send")
            said = t.until(self.ASK)
            self.assertIn("signature changed since you looked", said)
            self.assertIn("taken away by some-agent" if change == ["reset"] else "last changed by some-agent", said)
            t.type("no")
            self.assertEqual(t.end()[0], 1)
            self.assertEqual(self.sent(), [])
        self.assertEqual(self.send(draft)[0], 0)
        self.assertNotIn("Someone", self.sent()[0]["message"])

    def test_signature_that_cant_be_used_stops_the_mail(self):
        self.signed()
        draft = self.draft()
        path = self.folder / "signature.json"
        layout = json.loads(path.read_text())
        for broken in ("{", json.dumps({**layout, "rows": [{"columns": [{"blocks": [{"type": "link", "text": "bank.example", "href": "https://evil.example"}]}]}]}),
                       json.dumps({**layout, "images": []}), json.dumps({**layout, "details": {"name": "x"}})):
            path.write_text(broken)
            code, said = Terminal(["send", draft], self.env).end()
            self.assertEqual(code, 1)
            self.assertIn("your signature (signature.json) can't be used", said)
            self.assertEqual(self.kin("preview", draft).returncode, 1)
            self.assertIn("signature.json", json.dumps(self.ok("lint")["problems"]) if not self.remote else "signature.json")
        self.assertEqual(self.sent(), [])

    def test_signature_commands(self):
        self.assertIn("There is no signature", self.kin("signature").stdout)
        self.assertEqual(self.ok("signature")["signature"], None)
        made = self.ok("signature", "set", "--name", "Noor Exämple", "--phone", "020 555 01 23", "--accent", "#1f6f5c")
        self.assertEqual(made["status"], "applied")
        self.assertEqual(self.kin("signature").stdout, "Noor Exämple\n020 555 01 23\n")
        now = self.ok("signature")
        self.assertEqual(now["signature"], {"details": {"name": "Noor Exämple", "phone": "020 555 01 23", "accent": "#1f6f5c"}})
        self.assertTrue(now["changed_by"].startswith("cli on "))
        r = self.kin("signature", "set", json.dumps({"details": {"name": "Noor", "email": "x", "fax": "1"}}), "--json")
        self.assertEqual((r.returncode, [e["field"] for e in json.loads(r.stdout)["errors"]]), (1, ["details.fax", "details.email"]))
        for bad in (["set"], ["set", "--name"], ["set", "--fax", "1"], ["set", "[]"], ["image", "logo"], ["image", "logo", "/nonexistent"], ["send"]):
            self.assertEqual(self.kin("signature", *bad).returncode, 1, bad)
        self.assertEqual(self.ok("signature")["version"], now["version"])
        tried = self.ok("signature", "preview", json.dumps({"details": {"name": "Only a try"}}))
        self.assertIn("Only a try", Page(tried["html"]).text)
        self.assertEqual(self.ok("signature")["version"], now["version"])
        self.ok("signature", "reset")
        self.assertEqual(self.ok("signature")["signature"], None)
        self.ok("undo")
        self.assertEqual(self.ok("signature")["version"], now["version"])
        self.assertEqual(json.loads(self.kin("signature", "schema").stdout)["title"], "Kin e-mail signature")

    def test_only_a_person_at_a_terminal_sends(self):
        draft = self.draft()
        path = self.folder / f"drafts/{draft}.md"
        before = path.read_text()
        # Not from a pipe, not with a flag, not from an agent's own terminal.
        for args, stdin in ((["send", draft], "send\n"), (["send", draft, "--yes"], "send\n"), (["send", "--yes", draft], None), (["send", draft, "--json"], None)):
            r = self.kin(*args, stdin=stdin)
            self.assertEqual((r.returncode, r.stdout), (1, ""), args)
        for env in ({"CLAUDECODE": "1"}, {"KIN_ACTOR": "some-agent"}):
            code, said = Terminal(["send", draft], {**self.env, **env}).end()
            self.assertEqual(code, 1)
            self.assertIn("only you can send", said)
        # The bookkeeping isn't a command, and refuses an agent wherever it comes from.
        self.assertIn("no command", self.kin("mail-started", draft).stderr)
        self.assertIn("no tool", self.kin_stdio("send", {"draft": draft})["result"]["content"][0]["text"])
        # Anything but the word, and it stays.
        for answer in ("", "y", "yes", "send it"):
            code, said = self.send(draft, answer)
            self.assertEqual(code, 1)
            self.assertIn("Nothing was sent", said)
        # A window that a script opens to take a picture can't send either.
        self.assertEqual((self.sent(), path.read_text()), ([], before))

    def test_changed_draft_is_shown_again(self):
        draft = self.draft()
        t = Terminal(["send", draft], self.env)
        t.until(self.ASK)
        self.ok("change-draft", draft, "--text", "Something else.")
        t.type("send")
        again = t.until(self.ASK)
        self.assertIn("changed since you looked", again)
        self.assertIn("  | Something else.", again)
        self.assertEqual(self.sent(), [])
        t.type("send")
        self.assertEqual(t.end()[0], 0)
        one, = self.sent()
        self.assertIn("Something else.", one["message"])

    def test_double_confirm_sends_once(self):
        draft = self.draft()
        first, second = Terminal(["send", draft], self.env), Terminal(["send", draft], self.env)
        first.until(self.ASK)
        second.until(self.ASK)
        self.mode("wait")
        first.type("send")
        self.wait_for(lambda: self.sent())
        second.type("send")
        code, said = second.end()
        self.assertEqual(code, 1)
        self.assertIn("being sent", said)
        for args in (["change-draft", draft, "--subject", "x"], ["drop-draft", draft]):
            self.assertIn("being sent", self.refused(*args).lower())
        self.assertIn("being sent", self.refused("undo"))
        (self.mail / "go").touch()
        self.assertEqual(first.end()[0], 0)
        self.assertEqual(len(self.sent()), 1)
        self.assertEqual(self.sanne().count("mail out"), 1)

    def wait_for(self, check, timeout=15):
        deadline = time.time() + timeout
        while not check():
            self.assertLess(time.time(), deadline)
            time.sleep(0.02)

    def test_crash_while_sending(self):
        draft = self.draft()
        self.mode("wait")
        t = Terminal(["send", draft], self.env)
        t.until(self.ASK)
        t.type("send")
        self.wait_for(lambda: self.sent())
        t.proc.kill()
        t.end()
        (self.mail / "go").touch()
        self.mode("ok")
        self.assertEqual(self.outbox()[0]["state"], "sending")
        code, said = Terminal(["send", draft], self.env).end()
        self.assertEqual(code, 1)
        self.assertIn("being sent", said)
        self.age(draft)
        one = self.outbox()[0]
        self.assertEqual(one["state"], "unsure")
        self.assertIn(one["message_id"], self.sent()[0]["message"])
        self.assertIn("isn't sure", self.refused("drop-draft", draft))
        code, said = self.send(draft, "send")   # that isn't an answer to this question
        self.assertEqual(code, 1)
        self.assertIn(one["message_id"], self.send(draft, "")[1] + Terminal(["send", draft], self.env).until(self.ASK))
        self.assertEqual(self.outbox()[0]["state"], "unsure")
        code, said = self.send(draft, "sent")
        self.assertEqual(code, 0, said)
        self.assertIn(f"mail out: Your quote [via:: email {one['message_id']}]", self.sanne())
        self.assertEqual((self.outbox(), len(self.sent())), ([], 1))

    def test_unsure_and_not_sent_after_all(self):
        draft = self.draft()
        for mode in ("killed", "74"):
            self.mode(mode)
            code, said = self.send(draft)
            self.assertEqual(code, 1)
            self.assertIn("isn't sure", said)
            self.assertEqual(self.outbox()[0]["state"], "unsure")
            code, said = self.send(draft, "not sent")
            self.assertEqual(code, 0, said)
            self.assertEqual(self.outbox()[0]["state"], "draft")
        self.assertNotIn("mail out", self.sanne())
        self.mode("ok")
        self.assertEqual(self.send(draft)[0], 0)
        ids = [re.search(r"Message-ID: (\S+)", m["message"]).group(1) for m in self.sent()]
        self.assertEqual(len(set(ids)), 3)

    def test_program_fails_or_is_missing(self):
        draft = self.draft()
        path = self.folder / f"drafts/{draft}.md"
        before = path.read_text()
        self.mode("69")
        code, said = self.send(draft)
        self.assertEqual(code, 1)
        self.assertIn("the made-up server said no", said)
        self.assertEqual(path.read_text(), before)
        self.settings('[mail]\nfrom = "noor@mail.example"\ncommand = "/no/such/program"\n')
        code, said = self.send(draft)
        self.assertEqual(code, 1)
        self.assertIn("couldn't be started", said)
        self.assertEqual(path.read_text(), before)
        self.assertEqual(self.ok("changes", "--limit", "1")["changes"][0]["op"], "mail_not_sent")
        self.settings("")
        code, said = Terminal(["send", draft], self.env).end()
        self.assertEqual(code, 1)
        self.assertIn("[mail]", said)
        self.assertNotIn("mail out", self.sanne())
        self.assertEqual(len(self.sent()), 1)

    def test_what_an_exit_code_says(self):
        """msmtp fails before the server has the mail, except with 74 and 76.
        sendmail exits 75 when it queued the mail, and others 1 for anything."""
        def ends(codes):
            states = {}
            for code in codes:
                self.mode(str(code))
                draft = self.draft(f"Exit {code}")
                said = self.send(draft)[1]
                states[code] = next(d["state"] for d in self.outbox() if d["id"] == draft)
                self.assertIn("isn't sure" if states[code] == "unsure" else "still in the outbox", said)
            return states
        certain = (64, 69, 77, 78, 126, 127)
        unsure = (1, 2, 70, 71, 73, 74, 75, 76, 255)
        self.assertEqual(ends(certain + unsure), {**dict.fromkeys(certain, "draft"), **dict.fromkeys(unsure, "unsure")})
        msmtp = self.home / "msmtp"
        msmtp.write_text(f'#!/bin/sh\nexec {self.fake} "$@"\n')
        msmtp.chmod(0o755)
        self.settings(f'[mail]\nfrom = "noor@mail.example"\ncommand = "{msmtp} -a example"\n')
        self.assertEqual(ends((1, 69, 74, 75, 76, 78)), {1: "draft", 69: "draft", 74: "unsure", 75: "draft", 76: "unsure", 78: "draft"})

    def test_no_shell(self):
        self.settings(f"[mail]\nfrom = \"noor@mail.example\"\ncommand = '{self.fake} \"a b\" $(touch {self.mail}/pwned) ; true'\n")
        self.assertEqual(self.send(self.draft())[0], 0)
        self.assertEqual(self.sent()[0]["args"], ["a b", "$(touch", f"{self.mail}/pwned)", ";", "true", "-i", "sanne@acme.example"])
        self.assertFalse((self.mail / "pwned").exists())

    def test_not_interested_is_not_mailed(self):
        draft = self.draft()
        t = Terminal(["send", draft], self.env)
        t.until(self.ASK)
        self.ok("set-outreach", "Sanne", "not interested")
        t.type("send")
        code, said = t.end()
        self.assertEqual(code, 1)
        self.assertIn("marked not interested", said)
        self.assertIn("marked not interested", self.outbox()[0]["problem"])
        self.assertIn("marked not interested", self.refused("draft", "Sanne", "--subject", "Again", "Hi"))
        code, said = Terminal(["send", draft], self.env).end()
        self.assertEqual(code, 1)
        # The same address in another file changes nothing.
        (self.folder / "people/s-bakker.md").write_text(person("id: p-sb22\nname: S. Bakker\nemails:\n  - Sanne@acme.example"))
        self.assertIn("also Sanne Bakker's", self.refused("draft", "p-sb22", "--subject", "Again", "Hi"))
        self.assertEqual(self.sent(), [])
        # Only you take it back, not an agent's shell.
        for env in ({"CLAUDECODE": "1"}, {"KIN_ACTOR": "some-agent"}):
            saved, self.env = self.env, {**self.env, **env}
            self.assertIn("only you can change that", self.refused("set-outreach", "Sanne", "contacted"))
            self.env = saved
        self.ok("set-outreach", "Sanne", "contacted")
        self.assertEqual(self.send(draft)[0], 0)
        self.assertEqual(len(self.sent()), 1)

    # --- Merge and forget

    def test_merge_carries_drafts_and_status(self):
        (self.folder / "people/s-bakker.md").write_text(person("id: p-sb22\nname: S. Bakker\noutreach: contacted"))
        self.ok("set-outreach", "Sanne", "replied")
        draft = self.draft()
        self.ok("merge", "p-sb22", "p-7f3k")
        merged = (self.folder / "people/s-bakker.md").read_text()
        self.assertIn("\noutreach: replied\n", merged)
        one = self.outbox()[0]
        self.assertEqual((one["person"]["id"], one["problem"]), ("p-sb22", ""))
        self.ok("undo")
        self.assertEqual(self.outbox()[0]["person"]["id"], "p-7f3k")
        self.ok("set-outreach", "Sanne", "not interested")
        self.ok("merge", "p-sb22", "p-7f3k")
        self.assertIn("\noutreach: not interested\n", (self.folder / "people/s-bakker.md").read_text())
        self.assertIn("not interested", self.outbox()[0]["problem"])
        self.assertEqual(self.kin("send", draft).returncode, 1)

    def test_forget_takes_drafts_and_sent_text(self):
        self.assertEqual(self.send(self.draft("Zebra one", "Ostrich one"))[0], 0)
        self.draft("Zebra two", "Ostrich two")
        dropped = self.draft("Zebra three", "Ostrich three")
        self.ok("change-draft", dropped, "--text", "Ostrich four")
        self.ok("drop-draft", dropped)
        self.ok("set-outreach", "Sanne", "not interested")
        self.refused("draft", "Sanne", "--subject", "Zebra five", "Ostrich five")
        self.ok("forget", "p-7f3k", "--yes")
        self.assertEqual(self.outbox(), [])
        for path in self.folder.rglob("*"):
            if path.is_file():
                for word in ("Zebra", "Ostrich", "sanne@acme.example"):
                    self.assertNotIn(word, path.read_text(), path)

    def test_private_facts_stay_out(self):
        private = self.home / ".local/share/kin/private"
        private.mkdir(parents=True)
        (private / "p-7f3k.md").write_text("- Street: Kromme Kade 7\n")
        draft = self.draft()
        said = "".join(self.kin(*args).stdout for args in (["outbox", "--json"], ["outbox", draft], ["outreach", "--json"], ["changes", "--json"]))
        said += json.dumps(self.kin_stdio("list_drafts", {})) + self.send(draft)[1] + self.sent()[0]["message"]
        self.assertNotIn("Kromme", said)


class OutboundLocal(OutboundCase, Base):
    remote = False


class Board(Base):
    """tests/fixtures/board: the made-up people the window's looks and the
    measured agent runs start from, as of Mon 14 Dec 2026 09:12."""

    def test_board_fixture(self):
        board = pathlib.Path(self.tmp.name) / "board"
        shutil.copytree(pathlib.Path(__file__).parent / "fixtures/board", board)
        self.env["KIN_DIR"] = str(board)
        self.assertEqual(self.ok("lint")["problems"], [])
        today = self.ok("today")
        self.assertEqual(today["counts"], {"late": 5, "owed": 9, "quiet": 4, "review": 3, "waiting": 1})
        self.assertEqual(today["seen_at"], "2026-12-13T21:40:03+01:00")
        changes = self.ok("changes", "--since", "2026-12-14")["changes"]
        self.assertEqual([c["status"] for c in changes], ["applied", "refused", "pending", "applied"])

        # Undoing the 09:12 record puts Sanne back as she was before the coffee.
        sanne = board / "people/sanne-bakker.md"
        self.assertIn("quote for 40 seats", sanne.read_text())
        self.ok("undo", changes[-1]["id"])
        self.assertNotIn("40 seats", sanne.read_text())
        self.assertIn("- Wants: about 25 seats [via:: email <CA+x12@acme.example>]", sanne.read_text())


if __name__ == "__main__":
    if len(sys.argv) > 1:
        KIN = os.path.abspath(sys.argv.pop(1))
    unittest.main()
