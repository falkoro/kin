"""kin-graph against a sign-in and a Graph on this computer (fake_graph.py),
alone and behind `kin send`. Nothing here talks to Microsoft. Every address,
id and secret is made up."""

import base64
import email
import email.policy
import hashlib
import json
import os
import pathlib
import re
import socket
import ssl
import subprocess
import sys
import threading
import time
import unittest
import urllib.parse

import test_cli
from fake_graph import OK, TOKEN, FakeGraph

BUILD = pathlib.Path("build").resolve()

TENANT = "11111111-2222-3333-4444-555555555555"
CLIENT = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"
SECRET = "made~up/secret+with=signs&more"
MAIL = """From: "Noor, of Acme" <Noor@mail.example>
To: sanne@acme.example
Subject: =?UTF-8?B?w4k=?=
 =?UTF-8?B?w6k=?=
Date: Mon, 14 Dec 2026 09:12:03 +0100
Message-ID: <kin.20261214091203.abc@mail.example>
MIME-Version: 1.0
Content-Type: text/plain; charset=UTF-8
Content-Transfer-Encoding: quoted-printable

A body nobody may repeat =E2=82=AC
"""
LOOK = "; wait a few minutes, then look in Sent Items and also in Drafts"
NOT_SENT = {64, 65, 66, 67, 68, 69, 77, 78}


def error(code):
    return {"error": {"code": code, "message": "text of Microsoft's that isn't repeated"}}


def jwt(**claims):
    part = lambda o: base64.urlsafe_b64encode(json.dumps(o).encode()).decode().rstrip("=")
    return f"{part({'alg': 'none'})}.{part(claims)}.x"


class Base(test_cli.Base):
    program = "kin-graph-test"

    def setUp(self):
        super().setUp()
        self.fake = FakeGraph()
        self.addCleanup(self.fake.close)
        self.config = self.home / ".config/kin"
        self.config.mkdir(parents=True)
        self.secret(SECRET + "\n")
        self.graph_toml('secret_file = "graph-secret"')
        self.point(self.fake.url, self.fake.url)

    def point(self, sign_in, graph, speed="1"):
        self.env.update(KIN_GRAPH_TEST_SIGN_IN=sign_in, KIN_GRAPH_TEST_GRAPH=graph, KIN_GRAPH_TEST_SPEED=speed)

    def secret(self, text, mode=0o600):
        path = self.config / "graph-secret"
        path.write_text(text)
        path.chmod(mode)

    def graph_toml(self, credential, tenant=TENANT, client=CLIENT, senders="sales@mail.example, noor@mail.example"):
        (self.config / "graph.toml").write_text(f'[graph]\ntenant = "{tenant}"\nclient = "{client}"\nsenders = "{senders}"\n{credential}\n')

    def run_it(self, *args, stdin=MAIL):
        return subprocess.run([BUILD / self.program, *args], input=stdin.encode() if isinstance(stdin, str) else stdin,
                              capture_output=True, env=self.env, timeout=60)

    def ends(self, code, *says, stdin=MAIL, args=("-i", "sanne@acme.example")):
        """Runs it; checks the exit code and what it says, which is one line and
        holds no secret, token or piece of the mail."""
        r = self.run_it(*args, stdin=stdin)
        said = (r.stdout + r.stderr).decode()
        self.assertEqual(r.returncode, code, said)
        for part in says:
            self.assertIn(part, said)
        for hidden in (SECRET, urllib.parse.quote(SECRET, safe=""), TOKEN, "nobody may repeat", "isn't repeated"):
            self.assertNotIn(hidden, said)
        if code:
            self.assertEqual((r.stdout, said.count("\n")), (b"", 1), said)
            self.assertLess(len(said), 300)   # Kin keeps the last 300 characters
        return said

    def key_and_certificate(self, days="30", name="IP:127.0.0.1"):
        path = self.config / "graph.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=" + name.split(":")[1], "-addext", f"subjectAltName={name}", "-days", days,
                        "-keyout", path, "-out", self.home / "cert.pem"], check=True, capture_output=True)
        with path.open("a") as f:
            f.write((self.home / "cert.pem").read_text())
        path.chmod(0o600)
        return path

    def tls(self, **how):
        """Another sign-in and Graph, over HTTPS. Only who trusts its certificate talks to it."""
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(self.key_and_certificate(**how))
        fake = FakeGraph(tls=context)
        self.addCleanup(fake.close)
        return fake


class Send(Base):
    def test_sent(self):
        self.assertEqual(self.ends(0), "")
        (one, path, headers, form), (two, send, sent, body) = self.fake.requests
        self.assertEqual(path, f"/{TENANT}/oauth2/v2.0/token")
        self.assertEqual(urllib.parse.parse_qs(form.decode()), {
            "client_id": [CLIENT], "client_secret": [SECRET], "grant_type": ["client_credentials"], "scope": ["https://graph.microsoft.com/.default"]})
        self.assertNotIn("authorization", headers)
        # The mailbox as graph.toml spells it, and a connection of its own.
        self.assertEqual(send, "/v1.0/users/noor@mail.example/sendMail")
        self.assertNotEqual(one, two)
        self.assertEqual((sent["content-type"], sent["authorization"]), ("text/plain", "Bearer " + TOKEN))
        self.assertEqual(base64.b64decode(body, validate=True), MAIL.replace("\n", "\r\n").encode())
        # Mail that already has CRLF goes as it is.
        self.ends(0, stdin=MAIL.replace("\n", "\r\n"))
        self.assertEqual(self.fake.sent()[1][3], body)

    def test_large(self):
        """Up to what fits in Graph's 4 MB, counted with the line ends and base64 it goes in."""
        mail = MAIL + ("x" * 70 + "\n") * 41000
        mail += "y" * (3000000 - len(mail) - mail.count("\n"))
        self.ends(65, "3 MB", stdin=mail + "y")
        self.ends(65, "3 MB", stdin=(mail + "y").replace("\n", "\r\n"))
        self.assertEqual(self.fake.connections, 0)
        self.ends(0, stdin=mail)
        self.assertEqual(base64.b64decode(self.fake.sent()[0][3]), mail.replace("\n", "\r\n").encode())
        self.assertEqual(len(self.fake.sent()[0][3]), 4000000)
        self.fake.graph = "drop body"
        self.ends(75, stdin=mail)
        self.assertEqual(len(self.fake.sent()), 2)

    def test_what_graph_answers(self):
        """The heart of it: what Kin may take as not sent, and what it may not."""
        refused = {400: (65, "ErrorMimeContentInvalid"), 401: (77, "InvalidAuthenticationToken"), 403: (77, "ErrorAccessDenied"),
                   404: (78, "ErrorInvalidUser"), 413: (65, "RequestEntityTooLarge"), 429: (69, "TooManyRequests")}
        for status, (code, name) in refused.items():
            self.assertIn(code, NOT_SENT)
            self.fake.graph = (status, error(name), {"Retry-After": "120"} if status == 429 else {})
            said = self.ends(code, name)
            if status == 429:
                self.assertIn("2 minutes", said)
        # Refused all the same when the explanation can't be read, and nothing odd is repeated.
        self.fake.graph = (403, b"<html>" + TOKEN.encode(), {})
        self.ends(77)
        self.fake.graph = (403, error(TOKEN), {})
        self.ends(77)
        self.fake.graph = (401, None, {"WWW-Authenticate": 'Negotiate, Basic realm="x"'})
        self.assertIn(self.run_it("-i", "sanne@acme.example", stdin=MAIL).returncode, (75, 77))
        unsure = (200, 201, 204, 304, 405, 408, 409, 418, 500, 502, 503, 504, 509)
        for status in unsure:
            self.fake.graph = (status, None if status in (204, 304) else error("Oops"), {"Retry-After": "0"})
            self.ends(75, f"status {status}", LOOK)
        self.assertEqual(len(self.fake.sent()), len(refused) + 3 + len(unsure))

    def test_no_clear_answer(self):
        """Also over TLS, where Qt hears of a closed connection differently."""
        secure = self.tls()
        self.env["KIN_GRAPH_TEST_TRUST"] = str(self.home / "cert.pem")
        for fake in (self.fake, secure):
            self.point(fake.url, fake.url)
            self.ends(0)
            for how in ("drop headers", "drop body", "drop read", "garbage", "cut"):
                before = len(fake.sent())
                fake.graph = how
                code = self.run_it("-i", "sanne@acme.example").returncode
                # Only when it hung up before the body can that be ruled out.
                self.assertIn(code, (69, 75) if how == "drop headers" else (75,), how)
                time.sleep(0.2)
                self.assertEqual(len(fake.sent()), before + 1, how)

    def test_silence(self):
        """All of its waiting together stays well within Kin's two minutes."""
        self.point(self.fake.url, self.fake.url, speed="0.08")
        for how in ("stall headers", "stall read"):
            before, start = len(self.fake.sent()), time.time()
            self.fake.graph = how
            self.ends(75, "didn't answer in time", LOOK)
            self.assertLess(time.time() - start, 12)
            self.assertEqual(len(self.fake.sent()), before + 1)
        self.fake.sign_in = "stall read"
        self.ends(69, "didn't answer in time")
        source = (pathlib.Path(__file__).parent.parent / "src/kingraph.cpp").read_text()
        waits = [int(n) for n in re.search(r"const int commandSeconds = (\d+), signInSeconds = (\d+), sendSeconds = (\d+);", source).groups()]
        whole = int(re.search(r"const int runSeconds = (\d+);", source).group(1))
        self.assertLess(sum(waits), whole)
        self.assertLessEqual(whole, 110)

    def test_time_is_up(self):
        """The limit on the whole run, wherever it hangs."""
        def ends(code, says, **stdin):
            start = time.time()
            r = subprocess.run([BUILD / self.program, "-i", "sanne@acme.example"], capture_output=True, env=self.env, timeout=60, **stdin)
            self.assertEqual(r.returncode, code, r.stderr)
            self.assertIn(says, r.stderr.decode())
            self.assertLess(time.time() - start, 15)
        self.env["KIN_GRAPH_TEST_RUN"] = "2"
        read, write = os.pipe()   # a mail that never comes to an end
        ends(69, "nothing was sent", stdin=read)
        os.close(read)
        os.close(write)
        self.fake.sign_in = "stall read"
        ends(69, "nothing was sent", input=MAIL.encode())
        self.assertEqual(self.fake.sent(), [])
        self.fake.sign_in, self.fake.graph = (200, OK, {}), "stall read"
        ends(75, LOOK, input=MAIL.encode())
        self.assertEqual(len(self.fake.sent()), 1)

    def test_name_lookup_hangs(self):
        """With DNS that says nothing, it ends when its own limits say so and
        not when the lookup gives up, which here takes 30 seconds."""
        self.env["LD_PRELOAD"] = str(next(BUILD.glob("*slow_lookup.so")))
        for sign_in, graph in (("http://nowhere.invalid", self.fake.url), (self.fake.url, "http://nowhere.invalid")):
            self.point(sign_in, graph, speed="0.05")
            start = time.time()
            self.ends(69, "didn't answer in time")
            self.assertLess(time.time() - start, 15)
        self.assertEqual(self.fake.sent(), [])

    def test_graph_out_of_reach(self):
        """Before the mail leaves, it certainly wasn't sent."""
        with socket.create_server(("127.0.0.1", 0)) as closed:
            nobody = f"http://127.0.0.1:{closed.getsockname()[1]}"
        self.point(self.fake.url, nobody)
        self.ends(69, "nothing was sent")
        self.point(nobody, self.fake.url)
        self.ends(69)
        self.assertEqual(self.fake.sent(), [])

    def test_certificate_is_checked(self):
        """A server whose certificate isn't trusted, or is another's, gets
        neither the secret nor the mail."""
        for liar, trust in ((self.tls(), ""), (self.tls(name="DNS:graph.example"), str(self.home / "cert.pem"))):
            self.env["KIN_GRAPH_TEST_TRUST"] = trust
            self.point(self.fake.url, liar.url)
            self.ends(69, "nothing was sent")
            self.point(liar.url, self.fake.url)
            self.ends(69, "certificate")
            self.assertGreaterEqual(liar.connections, 2)
            self.assertEqual((liar.requests, self.fake.sent()), ([], []))

    def test_redirects_are_not_followed(self):
        elsewhere = FakeGraph()
        self.addCleanup(elsewhere.close)
        for status in (301, 302, 303, 307, 308):
            self.fake.sign_in, self.fake.graph = (200, OK, {}), (status, None, {"Location": elsewhere.url + "/v1.0/users/x/sendMail"})
            self.ends(75, str(status))
            self.fake.sign_in = (status, None, {"Location": elsewhere.url + "/token"})
            self.ends(69, str(status))
        self.assertEqual(elsewhere.connections, 0)
        self.assertEqual(len(self.fake.sent()), 5)

    def test_sign_in_fails(self):
        def answer(status, code):
            return (status, {"error": "invalid_client", "error_codes": [code], "error_description": f"AADSTS{code}: {SECRET} isn't repeated"}, {})
        for how, code, says in ((answer(401, 7000215), 77, "Value, not its ID"), (answer(401, 7000222), 77, "expired"), (answer(400, 700016), 77, "client ID"),
                                (answer(400, 90002), 77, "tenant"), (answer(401, 700027), 77, "certificate"), (answer(400, 12345), 77, "AADSTS12345"),
                                ((400, b"what", {}), 77, "graph.toml"), ((500, None, {}), 69, "500"), ((429, None, {}), 69, "429"), ((404, None, {}), 69, "404"),
                                ((200, b"what", {}), 69, "can't read"), ((200, {**OK, "access_token": "a\r\nX: b"}, {}), 69, "can't read"),
                                ((200, {"token_type": "Bearer"}, {}), 69, "can't read"),
                                ("drop headers", 69, "sign-in"), ("drop read", 69, "sign-in"), ("garbage", 69, "sign-in"), ("cut", 69, "sign-in")):
            self.fake.sign_in = how
            before = len(self.fake.requests)
            self.ends(code, says)
            self.assertEqual(len(self.fake.requests), before + 1)
        self.assertEqual(self.fake.sent(), [])

    def test_mail_that_is_refused(self):
        """Nothing goes out, not even to sign in, unless the mail is from an
        allowed sender to exactly the one address it was told."""
        def mail(old, new):
            self.assertIn(old, MAIL)
            return MAIL.replace(old, new)
        to, sender = "To: sanne@acme.example\n", 'From: "Noor, of Acme" <Noor@mail.example>\n'
        for bad in ("", "\n", "no headers\n\ntext", MAIL.split("\n\n")[0], "\n" + MAIL,
                    mail(to, ""), mail(to, "To: jan@acme.example\n"), mail(to, "To: sanne@acme.example, jan@acme.example\n"),
                    mail(to, "To: sanne@acme.example,\n jan@acme.example\n"), mail(to, to + to), mail(to, to + "To: jan@acme.example\n"),
                    mail(to, "To: Group: sanne@acme.example;\n"), mail(to, to + "Cc: jan@acme.example\n"), mail(to, to + "BCC: jan@acme.example\n"),
                    mail(to, to + "Resent-To: jan@acme.example\n"), mail(to, to + "Sender: jan@acme.example\n"), mail(to, to + "Bcc : jan@acme.example\n"),
                    mail(to, to + "X-Anything: 1\n"), mail(to, to + "Subject: again\n"), mail(to, to[:-1] + "\rBcc: jan@acme.example\n"),
                    mail(to, to[:-1] + "\0\n"), mail(sender, ""), mail(sender, sender + sender), mail(sender, "From: Noor\n"),
                    mail(sender, "From: noor@mail.example, jan@acme.example\n"), mail(sender, "From: jan@acme.example, Noor <noor@mail.example>\n"),
                    mail(sender, "From: Noor <noor@mail.example> <jan@acme.example>\n"), mail(sender, "From: <>\n")):
            self.ends(65, stdin=bad)
        self.ends(77, "jan@acme.example", stdin=mail(sender, "From: jan@acme.example\n"))
        self.ends(77, stdin=mail(sender, 'From: "noor@mail.example" <jan@acme.example>\n'))
        self.ends(65, args=("-i", "Sanne@acme.example"))
        self.assertEqual(self.fake.connections, 0)
        for good in ("From: noor@mail.example\n", "From: =?UTF-8?B?w4k=?=\n =?UTF-8?B?w6k=?=\n <noor@mail.example>\n",
                     'From: "a \\" <x@y.example> b" <noor@mail.example>\n', "From: Noor <noor@mail.example>\n"):
            self.ends(0, stdin=mail(sender, good))

    def test_arguments(self):
        """With Kin's "-i address" behind it, no argument may end in 0 without a mail."""
        for args in ((), ("-i",), ("sanne@acme.example",), ("-t",), ("-i", "a@b.example", "c@d.example"), ("--check", "-i", "sanne@acme.example"),
                     ("--version", "-i", "sanne@acme.example"), ("-i", "--check"), ("-i", "-t"), ("-i", "a@b.example,c@d.example")):
            self.ends(64, args=args)
        self.assertEqual(self.fake.connections, 0)
        self.assertRegex(self.ends(0, args=("--version",)), r"^kin-graph \d")


class Setup(Base):
    def test_secret_file(self):
        for mode in (0o644, 0o640, 0o604, 0o620, 0o660, 0o777):
            self.secret(SECRET, mode)
            self.ends(78, "chmod 600")
        for text in ("", " \n", "one\ntwo\n"):
            self.secret(text)
            self.ends(78, "one line")
        (self.config / "graph-secret").unlink()
        self.ends(78, "graph-secret can't be read")
        self.assertEqual(self.fake.connections, 0)
        (self.home / "elsewhere").write_text(SECRET)
        (self.home / "elsewhere").chmod(0o600)
        self.graph_toml('secret_file = "~/elsewhere"')
        self.ends(0)

    def test_secret_command(self):
        program = self.home / "vault"
        program.write_text('#!/bin/sh\necho "$1" >> "$0.args"\necho "nobody may repeat this" >&2\n'
                           f"case $1 in fail) echo '{SECRET}'; exit 1;; hang) sleep 30;; none) ;; *) echo '{SECRET}';; esac\n")
        program.chmod(0o755)
        self.point(self.fake.url, self.fake.url, speed="0.05")
        for arg in ("fail", "hang"):
            self.graph_toml(f"secret_command = '{program} {arg}'")
            self.ends(78, "run it yourself")
        for nothing in ('"/no/such/program"', "'\"'", "'\"\"'"):
            self.graph_toml("secret_command = " + nothing)
            self.ends(78, "run it yourself")
        self.point(self.fake.url, self.fake.url)
        self.graph_toml(f"secret_command = '{program} none'")
        self.ends(78, "one line")
        self.assertEqual(self.fake.connections, 0)
        self.graph_toml(f"secret_command = '{program} \"$(touch {self.home}/pwned)\"'")
        self.ends(0)
        self.assertFalse((self.home / "pwned").exists())
        self.assertEqual(urllib.parse.parse_qs(self.fake.requests[0][3].decode())["client_secret"], [SECRET])

    def test_certificate(self):
        pem = self.key_and_certificate()
        self.graph_toml('certificate = "graph.pem"')
        self.ends(0)
        form = {k: v[0] for k, v in urllib.parse.parse_qs(self.fake.requests[0][3].decode()).items()}
        self.assertNotIn("client_secret", form)
        self.assertEqual(form["client_assertion_type"], "urn:ietf:params:oauth:client-assertion-type:jwt-bearer")
        self.assertNotIn(b"PRIVATE", self.fake.requests[0][3])
        head, claims, signature = form["client_assertion"].split(".")
        decode = lambda part: base64.urlsafe_b64decode(part + "=" * (-len(part) % 4))
        der = ssl.PEM_cert_to_DER_cert((self.home / "cert.pem").read_text())
        self.assertEqual({**json.loads(decode(head)), "x5t#S256": decode(json.loads(decode(head))["x5t#S256"])},
                         {"alg": "PS256", "typ": "JWT", "x5t#S256": hashlib.sha256(der).digest()})
        said = json.loads(decode(claims))
        self.assertEqual((said["aud"], said["iss"], said["sub"]), (f"{self.fake.url}/{TENANT}/oauth2/v2.0/token", CLIENT, CLIENT))
        self.assertLess(abs(said["nbf"] - time.time()), 30)
        self.assertEqual(said["exp"] - said["nbf"], 300)
        (self.home / "signature").write_bytes(decode(signature))
        public = subprocess.run(["openssl", "x509", "-in", self.home / "cert.pem", "-pubkey", "-noout"], capture_output=True, check=True).stdout
        (self.home / "public").write_bytes(public)
        subprocess.run(["openssl", "dgst", "-sha256", "-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:32", "-verify", self.home / "public",
                        "-signature", self.home / "signature"], input=f"{head}.{claims}".encode(), check=True, capture_output=True)

        before = self.fake.connections
        pem.chmod(0o640)
        self.ends(78, "chmod 600")
        pem.write_text((self.home / "cert.pem").read_text())
        pem.chmod(0o600)
        self.ends(78, "openssl")   # no key
        pem.write_text("nothing")
        self.ends(78, "no certificate")
        self.assertEqual(self.fake.connections, before)

    def test_bad_settings(self):
        good = (self.config / "graph.toml").read_text()
        for change, says in ((dict(credential=""), "exactly one"), (dict(credential='secret_file = "a"\nsecret_command = "b"'), "exactly one"),
                             (dict(credential=f'secret = "{SECRET}"'), "never goes in it"), (dict(credential='[other]\nx = 1'), "only have these"),
                             (dict(tenant="common"), "tenant"), (dict(tenant="a/../b"), "tenant"), (dict(tenant=""), "tenant"), (dict(client="kin"), "client"),
                             (dict(senders=""), "senders"), (dict(senders="noor"), "senders"), (dict(senders="noor@mail.example, <x@y.example>"), "senders")):
            self.graph_toml(**{"credential": 'secret_file = "graph-secret"', **change})
            self.ends(78, says)
        (self.config / "graph.toml").write_text(good.replace('"sales@mail.example, noor@mail.example"', '["noor@mail.example"]'))
        self.ends(78, "one pair of quotes")
        (self.config / "graph.toml").unlink()
        self.ends(78, "README")
        self.assertEqual(self.fake.connections, 0)

    def test_check(self):
        check = dict(args=("--check",), stdin="")
        self.assertIn("isn't set yet", self.ends(0, "noor@mail.example", "Nothing was sent", "doesn't show what", **check))
        (self.config / "kin.toml").write_text('[mail]\nfrom = "Noor <noor@mail.example>"\ncommand = "kin-graph"\n')
        for claims, says in ((dict(roles=["Mail.Send"]), "EVERY mailbox"), (dict(), "Exchange Online"), (dict(roles=["Mail.Read", "Mail.Send", "\x1b[2J"]), "take it away: Mail.Read.")):
            self.fake.sign_in = (200, {**OK, "access_token": jwt(**claims)}, {})
            self.assertNotIn("\x1b", self.ends(0, "sends as noor@mail.example", says, **check))
        self.fake.sign_in = (401, {"error_codes": [7000222]}, {})
        self.ends(77, "expired", **check)
        before = self.fake.connections
        (self.config / "kin.toml").write_text('[mail]\nfrom = "jan@acme.example"\n')
        self.ends(77, "kin.toml", **check)
        self.assertEqual(self.fake.connections, before)
        self.assertEqual(self.fake.sent(), [])


class Installed(Base):
    """The program people get. It isn't let near Microsoft: a proxy on this
    computer is its only way out, and that refuses."""
    program = "kin-graph"

    def test_goes_only_to_microsoft(self):
        seen = []
        proxy = socket.create_server(("127.0.0.1", 0))
        self.addCleanup(proxy.close)

        def serve():
            while True:
                try:
                    peer, _ = proxy.accept()
                except OSError:
                    return
                with peer:
                    seen.append(peer.recv(65536).decode("latin-1"))
                    peer.sendall(b"HTTP/1.1 403 No\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
        threading.Thread(target=serve, daemon=True).start()
        address = f"http://127.0.0.1:{proxy.getsockname()[1]}"
        self.env.update({name: address for name in ("http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY", "all_proxy", "ALL_PROXY")})
        self.ends(69, "sign-in")
        self.assertTrue(seen)
        for line in seen:
            self.assertRegex(line, r"^CONNECT login\.microsoftonline\.com:443 HTTP/1\.[01]\r\n")
            self.assertNotIn(SECRET, line)
        self.assertEqual(self.fake.connections, 0)   # the test program's settings do nothing here


class Chain(Base):
    """From the outbox, through `kin send` at a terminal, to Graph's door."""
    ASK = test_cli.OutboundCase.ASK
    draft, outbox, send, sanne = (getattr(test_cli.OutboundCase, name) for name in ("draft", "outbox", "send", "sanne"))

    def setUp(self):
        super().setUp()
        (self.config / "kin.toml").write_text(f'[mail]\nfrom = "Noor Exämple <noor@mail.example>"\ncommand = "{BUILD / self.program}"\n')

    def test_sent(self):
        text = "Hallo Sanne,\n\nCafé für 40 – 😀\n.\nNoor"
        code, said = self.send(self.draft("Een offerte – 😀", text))
        self.assertEqual(code, 0, said)
        self.assertIn("Sent to Sanne Bakker", said)
        one, = self.fake.sent()
        mail = email.message_from_bytes(base64.b64decode(one[3]), policy=email.policy.default)
        self.assertEqual((mail["To"], mail["Subject"], mail.get_body(("plain",)).get_content().replace("\r\n", "\n").rstrip("\n")), ("sanne@acme.example", "Een offerte – 😀", text))
        self.assertIn(f"mail out: Een offerte – 😀 [via:: email {mail['Message-ID']}]", self.sanne())
        self.assertEqual(self.outbox(), [])
        # The longest mail Kin writes, with a signature and its picture.
        self.ok("signature", "image", "logo", str(test_cli.FIXTURES / "logo.png"))
        self.ok("signature", "set", "--name", "Noor Exämple", "--image", "logo")
        self.assertEqual(self.send(self.draft("Lang", "€" * 50000))[0], 0)
        self.assertEqual(len(self.fake.sent()), 2)
        mail = email.message_from_bytes(base64.b64decode(self.fake.sent()[1][3]), policy=email.policy.default)
        self.assertEqual([p.get_content_type() for p in mail.walk()], ["multipart/alternative", "text/plain", "multipart/related", "text/html", "image/png"])

    def test_not_sent(self):
        draft = self.draft()
        for how, says in (((403, error("ErrorAccessDenied"), {}), "doesn't let this app send as noor@mail.example"), (429, "too many requests"), (401, "--check")):
            self.fake.graph = how
            before = len(self.fake.sent())
            code, said = self.send(draft)
            self.assertEqual(code, 1)
            self.assertIn(says, said)
            self.assertIn("still in the outbox", said)
            self.assertEqual((self.outbox()[0]["state"], len(self.fake.sent())), ("draft", before + 1))
        self.fake.sign_in = 401
        self.assertIn("still in the outbox", self.send(draft)[1])
        self.graph_toml('secret_file = "graph-secret"', senders="sales@mail.example")
        self.assertIn("isn't one of the senders", self.send(draft)[1])
        self.assertEqual((len(self.fake.sent()), self.outbox()[0]["state"]), (3, "draft"))
        self.assertNotIn("mail out", self.sanne())

    def test_unsure(self):
        for how in ("drop read", 503, "garbage"):
            self.fake.graph = how
            draft = self.draft(f"Mail {how}")
            before = len(self.fake.sent())
            code, said = self.send(draft)
            self.assertEqual(code, 1)
            self.assertIn("isn't sure", said)
            self.assertRegex(said, LOOK + r"[^.;]*\. Look in your Sent folder before you do anything else\.")
            self.assertEqual(next(d["state"] for d in self.outbox() if d["id"] == draft), "unsure")
            time.sleep(0.2)
            self.assertEqual(len(self.fake.sent()), before + 1)
        # A check left in the settings by mistake never counts as a sent mail.
        self.fake.graph = 202
        (self.config / "kin.toml").write_text(f'[mail]\nfrom = "noor@mail.example"\ncommand = "{BUILD / self.program} --check"\n')
        self.assertIn("still in the outbox", self.send(self.draft("Check"))[1])


if __name__ == "__main__":
    if len(sys.argv) > 1:
        test_cli.KIN = os.path.abspath(sys.argv.pop(1))
        BUILD = pathlib.Path(test_cli.KIN).parent
    unittest.main()
