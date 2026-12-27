"""kin serve: the commands and MCP over HTTP, with device tokens. Every MCP
case reruns here over /mcp. Every person here is made up; addresses use
.example."""

import base64
import hashlib
import json
import os
import pathlib
import re
import shutil
import socket
import statistics
import subprocess
import sys
import time
import urllib.error
import urllib.request

import recording_proxy
import test_cli
import test_mcp

KIN = "build/kin"


def start_server(env, data, extra_env=None):
    proc = subprocess.Popen([KIN, "serve", "--data", str(data), "--port", "0"], env=dict(env, **(extra_env or {})),
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    lines = []
    while True:
        line = proc.stdout.readline()
        if not line:
            raise AssertionError("kin serve didn't start: " + "".join(lines) + proc.stderr.read())
        lines.append(line)
        m = re.match(r"Listening on (http://\S+)", line)
        if m:
            break
    # The token hint, when there is one, comes right after.
    proc.banner = "".join(lines)
    return proc, m.group(1)


def stop_server(proc):
    proc.terminate()
    proc.wait(5)
    rest = proc.stdout.read()
    proc.stdout.close()
    proc.stderr.close()
    return proc.banner + rest


def post(url, body, token=None, headers=None):
    data = body if isinstance(body, bytes) else json.dumps(body).encode()
    h = {"Content-Type": "application/json", **(headers or {})}
    if token:
        h["Authorization"] = "Bearer " + token
    request = urllib.request.Request(url, data=data, headers=h, method="POST")
    try:
        with urllib.request.urlopen(request, timeout=30) as r:
            return r.status, r.read(), r.headers
    except urllib.error.HTTPError as e:
        return e.code, e.read(), e.headers


class Http:
    """MCP over POST /mcp: replies wait in a queue until the test reads them."""

    def __init__(self, base, token, query="", sentence=None):
        self.url, self.token, self.sentence = base + "/mcp" + query, token, sentence
        self.session = None
        self.replies = []

    def send_raw(self, line):
        headers = {"Accept": "application/json, text/event-stream"}
        if self.session:
            headers["Mcp-Session-Id"] = self.session
        status, body, h = post(self.url, line.encode(), self.token, headers)
        if h.get("Mcp-Session-Id"):
            self.session = h["Mcp-Session-Id"]
        if status not in (200, 202, 400):
            raise AssertionError(f"/mcp answered {status}: {body!r}")
        if body:
            self.replies.append(json.loads(body))

    def receive(self):
        return self.replies.pop(0)

    def close(self):
        pass


class Served(test_mcp.Fixture):
    """The fixture folder served by kin serve, with a token for "laptop"."""

    def setUp(self):
        super().setUp()
        self.data = self.folder.parent
        token = subprocess.run([KIN, "token", "add", "laptop", "--data", str(self.data)], env=self.env,
                               capture_output=True, text=True, timeout=10)
        self.assertEqual(token.returncode, 0, token.stderr)
        self.token = token.stdout.strip()
        self.server, self.base = start_server(self.env, self.data)

    def tearDown(self):
        stop_server(self.server)
        super().tearDown()

    def api(self, command, body=None, token="self"):
        status, data, _ = post(f"{self.base}/api/{command}", body or {}, self.token if token == "self" else token)
        return status, json.loads(data) if data else None

    def transport(self, args=()):
        args = list(args)
        query, sentence = [], None
        if "--scope" in args:
            query.append("scope=" + args[args.index("--scope") + 1])
        if "--sentence" in args:
            job = args[args.index("--sentence") + 1]
            text = json.loads((self.home / f".local/state/kin/jobs/{job}.json").read_text())["sentence"]
            status, made = self.api("sentence", {"text": text})
            self.assertEqual(status, 200)
            sentence = made["sentence"]
            query.append("sentence=" + sentence)
        return Http(self.base, self.token, "?" + "&".join(query) if query else "", sentence)


class McpOverHttp(Served, test_mcp.McpCase):
    pass


class OutboundServed(test_cli.OutboundCase, test_cli.Base):
    """Every outreach, draft and sending case again, with the outbox on a
    server and the mail program on the client."""
    remote = True

    def setUp(self):
        super().setUp()
        data = self.folder.parent
        token = subprocess.run([KIN, "token", "add", "laptop", "--data", str(data)], env=self.env, capture_output=True, text=True, timeout=10)
        # The server has no [mail] settings of its own, and needs none.
        server_env = {**self.env, "XDG_CONFIG_HOME": str(self.home / "server-config")}
        self.server, self.base = start_server(server_env, data)
        self.token = token.stdout.strip()
        self.env = {**self.env, "KIN_SERVER": self.base, "KIN_TOKEN": self.token, "KIN_DIR": "/nonexistent"}

    def tearDown(self):
        stop_server(self.server)
        super().tearDown()

    def test_http_never_sends(self):
        draft = self.draft()
        self.assertEqual(post(f"{self.base}/api/send", {"draft": draft}, self.token)[0], 404)
        one = self.outbox()[0]
        body = {"draft": draft, "version": one["version"], "message_id": "<kin.12345678@mail.example>", "outcome": "sent"}
        for command in ("mail-started", "mail-ended"):
            for headers in ({}, {"Kin-Client": "claude-code"}):
                status, answer, _ = post(f"{self.base}/api/{command}", body, self.token, headers)
                self.assertEqual(status, 422, answer)
                self.assertIn("only you can", json.loads(answer)["reason"].lower())
        self.assertEqual(self.outbox()[0]["state"], "draft")
        self.assertEqual(self.sent(), [])
        refused = [c for c in self.ok("changes")["changes"] if c["status"] == "refused"]
        self.assertEqual(len(refused), 4)

    def test_server_gone_while_sending(self):
        draft = self.draft()
        self.mode("wait")
        t = test_cli.Terminal(["send", draft], self.env)
        t.until(self.ASK)
        t.type("send")
        self.wait_for(lambda: self.sent())
        self.server.kill()
        (self.mail / "go").touch()
        code, said = t.end()
        self.assertEqual(code, 0)
        self.assertIn("The mail was sent, but Kin couldn't record that", said)
        self.server.wait(5)
        self.server.stdout.close()
        self.server.stderr.close()
        self.server, self.base = start_server(self.env, self.folder.parent)
        self.env["KIN_SERVER"] = self.base
        self.age(draft)
        self.assertEqual(self.send(draft, "sent")[0], 0)
        self.assertEqual(self.sanne().count("mail out"), 1)
        self.assertEqual(len(self.sent()), 1)


UI, CARD = "io.modelcontextprotocol/ui", "text/html;profile=mcp-app"


class CardTests(Served):
    """The read-only card for a client with MCP Apps: what it is told, the
    page it reads and the data that comes with a result."""

    def host(self, capabilities={"extensions": {UI: {"mimeTypes": [CARD]}}}, query="?scope=upkeep"):
        t = Http(self.base, self.token, query)
        t.initialize = self.rpc(t, "initialize", {"protocolVersion": "2025-06-18", "capabilities": capabilities,
                                                  "clientInfo": {"name": "grok-bot", "version": "1"}})["result"]
        return t

    def tools(self, t):
        return {x["name"]: x for x in self.rpc(t, "tools/list")["result"]["tools"]}

    def test_only_a_client_with_cards_sees_them(self):
        for t in (self.host({}), self.host({"extensions": {UI: {"mimeTypes": ["text/html"]}}}), self.host({"extensions": {UI: {}}})):
            self.assertEqual(t.initialize["capabilities"], {"tools": {}})
            tools = self.tools(t)
            self.assertNotIn("show_draft", tools)
            self.assertFalse([x for x in tools.values() if "_meta" in x])
            for method in ("resources/list", "resources/read"):
                self.assertEqual(self.rpc(t, method, {"uri": "ui://kin/mail.html"})["error"]["code"], -32601)
            r = self.rpc(t, "tools/call", {"name": "write_draft", "arguments": {"who": "Sanne", "subject": "s", "text": "t"}})["result"]
            self.assertNotIn("_meta", r)
        for t in (self.host(), self.host({}, "?cards=1")):
            self.assertIn("resources", t.initialize["capabilities"])
            self.assertIn(UI, t.initialize["capabilities"]["extensions"])
            with_card = {n: x["_meta"]["ui"] for n, x in self.tools(t).items() if "_meta" in x}
            self.assertEqual(set(with_card), {"write_draft", "change_draft", "show_draft", "preview_signature"})
            for ui in with_card.values():
                self.assertEqual(ui, {"resourceUri": "ui://kin/mail.html", "visibility": ["model"]})   # the card can't call a tool

    def test_the_page(self):
        t = self.host()
        one, = self.rpc(t, "resources/list")["result"]["resources"]
        page, = self.rpc(t, "resources/read", {"uri": one["uri"]})["result"]["contents"]
        self.assertEqual((page["uri"], page["mimeType"]), ("ui://kin/mail.html", CARD))
        self.assertEqual(page["_meta"]["ui"]["csp"], {})   # nothing from anywhere
        text = page["text"]
        script = re.search(r"<script>(.*?)</script>", text, re.S).group(1)
        policy = re.search(r'Content-Security-Policy" content="([^"]*)"', text).group(1)
        self.assertIn("default-src 'none'", policy)
        self.assertIn("script-src 'sha256-" + base64.b64encode(hashlib.sha256(script.encode()).digest()).decode() + "'", policy)
        self.assertNotIn("script-src 'unsafe-inline'", policy)
        for never in ("tools/call", "ui/message", "ui/open-link", "ui/update-model-context", "innerHTML", "eval(", "fetch(", "<button", "<form", "<input", "onclick"):
            self.assertNotIn(never, text, never)
        self.assertFalse(re.findall(r"(?:src|href)=", text))
        self.assertIn("Waiting in your outbox. Send it in Kin.", text)
        self.assertEqual(self.rpc(t, "resources/read", {"uri": "ui://kin/other"})["error"]["code"], -32002)
        self.assertEqual(self.rpc(t, "resources/read", {"uri": "file:///etc/passwd"})["error"]["code"], -32002)

    def test_what_the_card_gets(self):
        t = self.host()
        def call(name, **args):
            return self.rpc(t, "tools/call", {"name": name, "arguments": args})["result"]
        call("add_signature_image", id="logo", data=base64.b64encode((test_mcp.FIXTURES / "logo.png").read_bytes()).decode())
        call("set_signature", signature={"details": {"name": "Noor", "image": "logo"}})
        made = call("write_draft", who="Sanne", subject="<img src=x onerror=1>", text="Hi <script>alert(1)</script>")
        card = made["_meta"]["kin/card"]
        self.assertEqual((card["draft"]["id"], card["draft"]["to"], card["draft"]["state"]), (made["structuredContent"]["draft"], "sanne@acme.example", "draft"))
        self.assertTrue(card["draft"]["by"].startswith("grok-bot on "))
        self.assertIn("&lt;script&gt;", card["html"])
        self.assertNotIn("<script", card["html"])
        self.assertIn("data:image/png;base64,", card["html"])
        self.assertNotIn("base64", made["content"][0]["text"])   # the model doesn't pay for the pictures
        id = card["draft"]["id"]
        self.assertIn("Shorter", call("change_draft", draft=id, text="Shorter")["_meta"]["kin/card"]["plain"])
        self.assertEqual(call("show_draft", draft=id)["_meta"]["kin/card"]["draft"]["id"], id)
        self.assertTrue(call("show_draft", draft="d-none")["isError"])
        self.assertEqual(card["alts"], [{"image": "logo", "text": "Noor"}])
        path = self.folder / "signature.json"
        whole = path.read_text()
        path.write_text("{")   # the draft is written all the same, and the card says why it is empty
        broken = call("write_draft", who="Sanne", subject="s", text="t")
        self.assertFalse(broken["isError"])
        self.assertIn("signature.json", broken["_meta"]["kin/card"]["reason"])
        path.write_text(whole)
        tried = call("preview_signature", signature={"details": {"name": "Someone"}})["_meta"]["kin/card"]
        self.assertNotIn("changed", tried)
        self.assertNotIn("draft", tried)
        self.assertNotIn("_meta", call("write_draft", who="Nobody", subject="s", text="t"))
        self.assertNotIn("mail out", (self.folder / "people/sanne-bakker.md").read_text())


def normal(value):
    """Ids and times made at the moment, replaced so two runs compare."""
    text = json.dumps(value, sort_keys=True)
    text = re.sub(r"c-\d{8}-\d{6}-[a-z0-9]{4}", "c-ID", text)
    text = re.sub(r"\b([kp])-[a-z0-9]{4}\b", r"\1-ID", text)
    text = re.sub(r"\d{2}:\d{2}(:\d{2})?([+-]\d{2}:\d{2}|Z)?", "TIME", text)
    text = re.sub(r"(cli|api) on (laptop|test)", "ACTOR", text)
    return json.loads(text)


class ServerTests(Served):
    def test_sentence_opens_one_session_for_its_device(self):
        other = subprocess.run([KIN, "token", "add", "desk", "--data", str(self.data)], env=self.env,
                               capture_output=True, text=True).stdout.strip()
        init = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                "params": {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "x", "version": "1"}}}
        status, made = self.api("sentence", {"text": "Sanne: coffee"})
        sid = made["sentence"]
        self.assertEqual(post(f"{self.base}/mcp?sentence={sid}", init, other)[0], 404)
        status, made = self.api("sentence", {"text": "Sanne: coffee"})
        sid = made["sentence"]
        self.assertEqual(post(f"{self.base}/mcp?sentence={sid}", init, self.token)[0], 200)
        self.assertEqual(post(f"{self.base}/mcp?sentence={sid}", init, self.token)[0], 404)

    def test_health_open_rest_closed(self):
        with urllib.request.urlopen(self.base + "/health", timeout=10) as r:
            health = json.loads(r.read())
        self.assertEqual((health["ok"], health["people"]), (True, 3))
        for token in (None, "kin_wrong", self.token):
            status, body = self.api("due", token=token)
            self.assertEqual(status, 200 if token == self.token else 401)
            status, _, headers = post(self.base + "/mcp", {"jsonrpc": "2.0", "id": 1, "method": "ping"}, token)
            self.assertEqual(status, 400 if token == self.token else 401)
            if token != self.token:
                self.assertEqual(headers["WWW-Authenticate"], "Bearer")
        revoke = subprocess.run([KIN, "token", "revoke", "laptop", "--data", str(self.data)], env=self.env, capture_output=True)
        self.assertEqual(revoke.returncode, 0)
        self.assertEqual(self.api("due")[0], 401)
        status, _, headers = post(self.base + "/nowhere", {}, self.token)
        self.assertEqual(status, 401)

    def test_api_equals_cli(self):
        local = self.data / "local-copy"
        shutil.copytree(self.folder, local / "Kin")
        env = dict(self.env, KIN_DIR=str(local / "Kin"), XDG_CACHE_HOME=str(local / "cache"))
        spec = {"who": "Sanne", "entry": {"type": "coffee", "text": "Wants 40 seats."},
                "followups": [{"due": "fri", "text": "Send the quote"}], "source": test_mcp.SAID}
        steps = [
            (["due"], "due", {}), (["quiet"], "quiet", {}), (["who", "Jan"], "who", {"text": "Jan"}),
            (["show", "Sanne"], "show", {"person": "Sanne"}), (["search", "seats"], "search", {"text": "seats"}),
            (["people"], "people", {}), (["today"], "today", {}),
            (["record", json.dumps(spec)], "record", spec), (["record", json.dumps(spec)], "record", spec),
            (["log", "Jan Smit", "Lunch", "--type", "meeting"], "log", {"person": "Jan Smit", "what": "Lunch", "type": "meeting"}),
            (["follow-up", "Jan Smit", "next week", "Return the ladder"], "follow-up",
             {"person": "Jan Smit", "when": "next week", "what": "Return the ladder"}),
            (["follow-up", "Sanne", "2026-12-01", "Too late"], "follow-up", {"person": "Sanne", "when": "2026-12-01", "what": "Too late"}),
            (["fact", "Jan Smit", "Drives", "a red van"], "fact", {"person": "Jan Smit", "key": "Drives", "value": "a red van"}),
            (["done", "Sanne", "k-81"], "done", {"person": "Sanne", "line": "k-81"}),
            (["snooze", "Jan Smit", "Return the ladder"], "snooze", {"person": "Jan Smit", "line": "Return the ladder"}),
            (["not-now", "Sanne"], "not-now", {"person": "Sanne"}), (["clear-deck"], "clear-deck", {}),
            (["new", "Ingrid Holm", "--kind", "friend"], "new", {"name": "Ingrid Holm", "kind": "friend"}),
            (["seen"], "seen", {}), (["undo"], "undo", {}), (["show", "nobody at all"], "show", {"person": "nobody at all"}),
            (["merge", "p-j4n5", "p-jdv1"], "merge", {"keep": "p-j4n5", "gone": "p-jdv1"}),
            (["signature"], "signature", {}), (["signature", "set", "--name", "Noor"], "set-signature", {"signature": {"details": {"name": "Noor"}}}),
            (["signature", "image", "dot", str(test_mcp.FIXTURES / "dot.gif")], "add-signature-image",
             {"id": "dot", "data": base64.b64encode((test_mcp.FIXTURES / "dot.gif").read_bytes()).decode()}),
            (["signature", "set", "{}"], "set-signature", {"signature": {}}), (["signature"], "signature", {}),
            (["signature", "preview", '{"details": {"name": "x"}}'], "preview-signature", {"signature": {"details": {"name": "x"}}, "embed_images": True}),
            (["signature", "remove-image", "dot"], "remove-signature-image", {"id": "dot"}), (["signature", "reset"], "reset-signature", {}),
            (["lint"], "lint", {}), (["changes", "--limit", "3"], "changes", {"limit": 3}),
        ]
        for cli, name, body in steps:
            r = subprocess.run([KIN, *cli, "--json"], env=env, capture_output=True, text=True, timeout=30)
            status, answer = self.api(name, body)
            expected = {0: 200, 1: 422 if r.stdout else 400}[r.returncode]
            self.assertEqual(status, expected, (cli, r.stderr, answer))
            if r.stdout:
                self.assertEqual(normal(answer), normal(json.loads(r.stdout)), cli)
            else:
                self.assertEqual(answer["error"], r.stderr.strip()[len("kin: "):], cli)

    def client_env(self):
        config = self.home / ".config/kin"
        config.mkdir(parents=True, exist_ok=True)
        (config / "kin.toml").write_text(f'[server]\nurl = "{self.base}"\n')
        (config / "token").write_text(self.token + "\n")
        return dict(self.env, KIN_DIR=str(self.home / "no-folder-here"))

    def test_cli_through_server(self):
        local = subprocess.run([KIN, "due", "--json"], env=self.env, capture_output=True, text=True)
        env = self.client_env()
        remote = subprocess.run([KIN, "due", "--json"], env=env, capture_output=True, text=True)
        self.assertEqual(remote.returncode, 0, remote.stderr)
        self.assertEqual(json.loads(remote.stdout), json.loads(local.stdout))
        spec = {"who": "Jan Smit", "entry": {"type": "call", "text": "Talked through the server."}, "source": test_mcp.SAID}
        r = subprocess.run([KIN, "record", "-", "--json"], input=json.dumps(spec), env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("Talked through the server.", (self.folder / "people/jan-smit.md").read_text())
        self.assertFalse((self.home / "no-folder-here").exists())

    def test_import_through_server(self):
        # The client reads the file; the server is only sent the cards.
        env = self.client_env()
        vcf = self.home / "contacts.vcf"
        vcf.write_text("BEGIN:VCARD\nVERSION:3.0\nFN:Mehmet Yilmaz\nEMAIL:mehmet@yilmaz.example\nEND:VCARD\n"
                       "BEGIN:VCARD\nVERSION:3.0\nFN:Jan Smit\nEND:VCARD\n")
        r = subprocess.run([KIN, "import", "vcard", str(vcf), "--json"], env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        result = json.loads(r.stdout)
        self.assertEqual((result["staged"], result["matched"]), (2, 1))
        status, today = self.api("today")
        self.assertEqual(status, 200)
        waiting = [c for c in today["waiting"] if c["source"]["kind"] == "import"]
        self.assertEqual(sorted(c["call"]["name"] for c in waiting), ["Jan Smit", "Mehmet Yilmaz"])
        self.assertFalse((self.folder / "people/mehmet-yilmaz.md").exists())
        r = subprocess.run([KIN, "add-new", "--json"], env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["added"], 1)
        self.assertTrue((self.folder / "people/mehmet-yilmaz.md").exists())

    def test_tell_through_server(self):
        env = self.client_env()
        agent = pathlib.Path(__file__).resolve().parent / "fake_agent.py"
        with open(self.home / ".config/kin/kin.toml", "a") as f:
            f.write(f'[agent]\ncommand = "{agent}"\n')
        fake = self.home / "fake"
        fake.mkdir()
        sentence = "Had coffee with Sanne from Acme, she wants a quote for 40 seats before 10 Jan."
        r = subprocess.run([KIN, "tell", sentence, "--json"], env=dict(env, FAKE_DIR=str(fake), FAKE_MODE="applied"),
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        job = json.loads(r.stdout)
        self.assertEqual((job["outcome"], job["writes"]), ("applied", 1))
        change = self.journal()[-1]
        self.assertEqual((change["actor"], change["source"]["kind"], change["source"]["quote"]),
                         ("fake-agent on laptop", "typed", sentence))
        self.assertTrue(change["sentence"].startswith("s-"))
        argv = json.loads(next(fake.glob("argv-*.json")).read_text())
        self.assertFalse([a for a in argv if self.token in a or "40 seats" in a])
        self.assertEqual((fake / "config-mode").read_text(), "0o600")

    def test_skill_install_server(self):
        bin_dir = self.home / "bin"
        bin_dir.mkdir()
        (bin_dir / "claude").write_text(test_cli.FAKE_CLAUDE)
        (bin_dir / "claude").chmod(0o755)
        log = self.home / "claude.log"
        env = dict(self.client_env(), PATH=f"{bin_dir}:{os.environ['PATH']}", FAKE_CLAUDE_LOG=str(log))

        (self.home / ".config/kin/token").write_text("kin_wrong\n")
        r = subprocess.run([KIN, "skill", "install", "--json"], env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 1)
        self.assertIn("kin token add", r.stderr)
        self.assertNotIn("add", log.read_text())

        (self.home / ".config/kin/token").write_text(self.token + "\n")
        r = subprocess.run([KIN, "skill", "install", "--json"], env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        added = json.loads(log.read_text().splitlines()[-1])
        # The token goes in on stdin, never as an argument.
        self.assertEqual(added, ["mcp", "add-json", "--scope", "user", "kin", "-",
                                 {"type": "http", "url": self.base + "/mcp", "headers": {"Authorization": "Bearer " + self.token}}])
        self.assertIn("~/.claude.json", json.loads(r.stdout)["token_note"])

    def test_backup_command(self):
        r = subprocess.run([KIN, "backup", "--data", str(self.data)], env=self.env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        today = self.data / "backups/2026-12-14"
        self.assertEqual(r.stdout, f"Backed up to {today}\n")
        self.assertEqual((today / "people/sanne-bakker.md").read_bytes(), (self.folder / "people/sanne-bakker.md").read_bytes())
        again = subprocess.run([KIN, "backup", "--data", str(self.data)], env=self.env, capture_output=True, text=True)
        self.assertEqual((again.returncode, again.stdout), (0, f"Today's backup is there already: {today}\n"))
        status, forgot = self.api("forget", {"person": "Jan Smit", "yes": True})
        self.assertEqual((status, forgot["backups_until"]), (200, "2027-01-13"))
        self.assertIn("stays in the nightly backups until Wed 13 Jan 2027", forgot["echo"])

    def test_actor_names_device(self):
        env = self.client_env()
        subprocess.run([KIN, "fact", "Jan Smit", "Drives", "a van"], env=env, capture_output=True, check=True)
        self.assertEqual(self.journal()[-1]["actor"], "cli on laptop")
        t = self.connect(client="fake-agent")
        self.call(t, "set_fact", who="Jan Smit", key="Bikes", value="yes", source=test_mcp.SAID)
        self.assertEqual(self.journal()[-1]["actor"], "fake-agent on laptop")
        # The header is a claim. Only "cli" and "window" themselves are the owner's, never a look-alike.
        for claim, name in (("cli", "cli"), ("window", "window"), ("CLI", "api"), ("Window", "api"), ("cli on laptop", "api"), ("window 2", "api"), ("codex", "codex")):
            status, answer, _ = post(f"{self.base}/api/fact", {"person": "Jan Smit", "key": "Asked by", "value": claim}, self.token, {"Kin-Client": claim})
            self.assertEqual(status, 200, answer)
            self.assertEqual(self.journal()[-1]["actor"], name + " on laptop")

    def test_restart_rebuilds_index(self):
        self.api("log", {"person": "Jan Smit", "what": "Before the restart"})
        stop_server(self.server)
        self.server, self.base = start_server(self.env, self.data)
        status, jan = self.api("show", {"person": "Jan Smit"})
        self.assertIn("Before the restart", json.dumps(jan["quoted"]["timeline"]))

    def test_empty_volume_start(self):
        empty = self.data / "empty-volume"
        proc, base = start_server(self.env, empty)
        banner = stop_server(proc)
        self.assertIn("0 people", banner)
        self.assertIn("No device tokens yet. Add one with: kin token add <device>", banner)
        for path in ("Kin/people", "Kin/orgs", "Kin/.kin", "Kin/kin.toml", "backups", "tokens"):
            self.assertTrue((empty / path).exists(), path)
        self.assertEqual(os.stat(empty / "tokens").st_mode & 0o777, 0o600)
        proc, base = start_server(self.env, empty)
        again = stop_server(proc)
        self.assertNotIn("kin:", again)

    def test_server_down_says_so(self):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        env = dict(self.env, KIN_SERVER=f"http://127.0.0.1:{port}", KIN_TOKEN="kin_x")
        r = subprocess.run([KIN, "due"], env=env, capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 1)
        self.assertTrue(r.stderr.startswith(f"kin: can't reach Kin at http://127.0.0.1:{port} ("), r.stderr)

    def test_server_today_follows_tz(self):
        env = {k: v for k, v in self.env.items() if k != "KIN_TODAY"}
        days = {}
        for zone in ("Pacific/Kiritimati", "Pacific/Pago_Pago"):
            proc, base = start_server(env, self.data, {"TZ": zone})
            status, body, _ = post(base + "/api/due", {}, self.token)
            stop_server(proc)
            days[zone] = json.loads(body)["today"]
            here = subprocess.run(["date", "+%Y-%m-%d"], env={"TZ": zone}, capture_output=True, text=True).stdout.strip()
            self.assertEqual(days[zone], here, zone)
        self.assertNotEqual(days["Pacific/Kiritimati"], days["Pacific/Pago_Pago"])

    def test_private_never_in_requests(self):
        proxy, log = recording_proxy.start(self.base)
        try:
            env = self.client_env()
            (self.home / ".config/kin/kin.toml").write_text(f'[server]\nurl = "http://127.0.0.1:{proxy.server_port}"\n')
            spec = {"who": "Sanne", "entry": {"type": "note", "text": "Met at the station."}, "source": test_mcp.SAID}
            for args in (["show", "Sanne"], ["record", json.dumps(spec)], ["private", "Sanne"], ["lint"]):
                r = subprocess.run([KIN, *args], env=env, capture_output=True, text=True, timeout=30)
                self.assertEqual(r.returncode, 0, (args, r.stderr))
        finally:
            proxy.shutdown()
            proxy.server_close()
        self.assertGreaterEqual(len(log), 4)
        self.assertFalse(any(b"Kromme" in entry for entry in log))
        for path in [*(self.data / "Kin").rglob("*"), *(self.data / "backups").rglob("*"), self.data / "tokens"]:
            if path.is_file():
                self.assertNotIn(b"Kromme", path.read_bytes(), path)

    def test_record_speed_at_server(self):
        for i in range(300):
            (self.folder / f"people/made-up-{i}.md").write_text(test_mcp.person(f"id: p-m{i:03d}\nname: Made Up {i}"))
        times = []
        for i in range(10):
            spec = {"who": "Sanne", "entry": {"type": "note", "text": f"Note {i}"}, "source": {"kind": "said", "quote": f"note {i}"}}
            started = time.perf_counter()
            status, body = self.api("record", spec)
            times.append((time.perf_counter() - started) * 1000)
            self.assertEqual(status, 200, body)
        median = statistics.median(times)
        print(f"\nPOST /api/record with 300 people: median {median:.0f} ms over 10 runs", file=sys.stderr)
        self.assertLess(median, 100)

    def raw(self, data):
        host, port = self.base[len("http://"):].split(":")
        with socket.create_connection((host, int(port)), timeout=15) as s:
            s.sendall(data)
            out = b""
            while chunk := s.recv(65536):
                out += chunk
        return int(out.split(b" ")[1]) if out.startswith(b"HTTP/1.1 ") else None

    def test_bad_requests(self):
        auth = f"Authorization: Bearer {self.token}\r\n".encode()
        body = b'{}'
        head = b"POST /api/due HTTP/1.1\r\nHost: x\r\nConnection: close\r\n" + auth
        self.assertEqual(self.raw(head + b"Content-Length: 2\r\n\r\n" + body), 200)
        self.assertEqual(self.raw(head + b"Transfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n0\r\n\r\n"), 400)
        self.assertEqual(self.raw(head + b"Transfer-Encoding: identity\r\nContent-Length: 2\r\n\r\n" + body), 400)
        self.assertEqual(self.raw(head + b"Content-Length: 2\r\nContent-Length: 2\r\n\r\n" + body), 400)
        self.assertEqual(self.raw(head + b"Content-Length: 2\r\nContent-Length: 5\r\n\r\n" + body), 400)
        self.assertEqual(self.raw(head + b"Content-Length : 2\r\n\r\n" + body), 400)
        self.assertEqual(self.raw(head + b"Content-Length: 2\r\n folded\r\n\r\n" + body), 400)
        self.assertEqual(self.raw(head + b"Content-Length: -1\r\n\r\n"), 400)
        self.assertEqual(self.raw(head + b"Content-Length: 9437184\r\n\r\n" + b"x" * 1024), 413)
        self.assertEqual(self.raw(b"\x16\x03\x01\x02\x00garbage\r\n\r\n"), 400)
        self.assertEqual(self.raw(b"GET /health HTTP/1.1\nHost: x\n\n"), 400)
        self.assertEqual(self.raw(b"POST /api/due HTTP/1.1\r\nConnection: close\r\n" + auth + b"Content-Length: 5\r\n\r\n{not}"), 400)
        self.assertEqual(self.raw(b"x" * 20000), 431)
        status, answer = self.api("due")
        self.assertEqual(status, 200)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        KIN = test_cli.KIN = test_mcp.KIN = os.path.abspath(sys.argv.pop(1))
    import unittest
    unittest.main()
