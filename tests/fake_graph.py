"""A Microsoft sign-in and Graph that send nothing, on 127.0.0.1. It writes
down every request that arrives, and answers, stalls or hangs up as told.

`sign_in` and `graph` say how each ends: a status, or (status, body, headers),
or one of these: "drop headers", "drop body", "drop read" hang up after the
headers, halfway through the body, or after all of it; "stall headers" and
"stall read" go silent there; "garbage" isn't HTTP; "cut" stops in the middle of
the answer's first line."""

import json
import socket
import threading

TOKEN = "made-up.token.for-tests"
OK = {"token_type": "Bearer", "expires_in": 3599, "access_token": TOKEN}


class FakeGraph:
    def __init__(self, tls=None):
        self.sign_in, self.graph = (200, OK, {}), 202
        self.connections = 0
        self.requests = []   # (connection, path, headers, body); a body that didn't arrive whole is None
        self.tls = tls
        self.closing = threading.Event()
        self.socket = socket.create_server(("127.0.0.1", 0))
        self.url = f"{'https' if tls else 'http'}://127.0.0.1:{self.socket.getsockname()[1]}"
        threading.Thread(target=self.serve, daemon=True).start()

    def close(self):
        self.closing.set()
        self.socket.shutdown(socket.SHUT_RDWR)
        self.socket.close()

    def sent(self):
        return [r for r in self.requests if r[1].endswith("/sendMail")]

    def serve(self):
        while True:
            try:
                peer, _ = self.socket.accept()
            except OSError:
                return
            self.connections += 1
            threading.Thread(target=self.talk, args=(peer, self.connections), daemon=True).start()

    def talk(self, peer, connection):
        try:
            with peer:
                if self.tls:
                    peer = self.tls.wrap_socket(peer, server_side=True)
                stream = peer.makefile("rb")
                while self.one(peer, stream, connection):
                    pass
        except OSError:
            pass

    def one(self, peer, stream, connection):
        """One request; whether the connection stays open for another."""
        line = stream.readline().decode()
        if not line:
            return False
        path, headers = line.split()[1], {}
        while (header := stream.readline().decode().rstrip("\r\n")):
            name, _, value = header.partition(":")
            headers[name.lower()] = value.strip()
        how = self.graph if path.endswith("/sendMail") else self.sign_in
        size = int(headers.get("content-length", 0))
        seen = [connection, path, headers, None]
        self.requests.append(seen)
        if how in ("drop headers", "stall headers"):
            return self.end(how)
        if how == "drop body":
            stream.read(size // 2)
            return False
        body = stream.read(size)
        if len(body) < size:
            return False
        seen[3] = body
        if how in ("drop read", "stall read"):
            return self.end(how)
        if how in ("garbage", "cut"):
            peer.sendall(b"what do you want?\r\n\r\n" if how == "garbage" else b"HTTP/1.1 20")
            return False
        status, answer, extra = how if isinstance(how, tuple) else (how, None, {})
        answer = b"" if answer is None else answer if isinstance(answer, bytes) else json.dumps(answer).encode()
        lines = [f"HTTP/1.1 {status} Whatever", f"Content-Length: {len(answer)}", *(f"{k}: {v}" for k, v in extra.items())]
        peer.sendall("\r\n".join(lines).encode() + b"\r\n\r\n" + answer)
        return True

    def end(self, how):
        if how.startswith("stall"):
            self.closing.wait(30)
        return False
