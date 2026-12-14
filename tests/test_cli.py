"""The command line, driven the way an agent drives it: no display, --json,
exit codes, stderr. Every person here is made up; addresses use .example."""

import concurrent.futures
import json
import os
import pathlib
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
