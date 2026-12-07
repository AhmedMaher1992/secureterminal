"""Scripted Telnet server for SecureTerminal's tests (Phase 10). Standard library only.

    python telnet_double.py --host 127.0.0.1 --port 0 --scenario normal

Prints "LISTENING <port>" once it accepts connections, then one "EVENT <name> <detail>" line per notable thing the
client did (negotiation answers, TTYPE, NAWS sizes, typed lines), and "DONE" when the scenario ends. It serves one
connection per scenario (several for "reconnect").

Scenarios:
  normal       WILL ECHO, WILL SGA, DO TTYPE, DO NAWS; asks for the terminal type; shows "login: ", echoes typed text
               and answers each line with "ok: <line>"; "size" prints the last NAWS size; "quit" closes.
  loop         toggles WILL/WONT ECHO and DO/DONT SGA 500 times without waiting: the client must stop answering.
  hostile-sb   an oversized subnegotiation (100 KB), a malformed one (IAC x inside SB), an SB for an option that is
               off, IAC at the very end of a chunk, then "ALIVE" so the test can see the session still works.
  environ      DO NEW-ENVIRON and SB NEW-ENVIRON SEND: the client must refuse and send no variables.
  unknown      WILL/DO for every option 0-254 except the supported ones: each must be refused exactly once.
  close        sends "bye" and closes at once (an unexpected end for the client).
  reconnect    like close for the first connection; the second connection gets "second" and stays open.
"""
from __future__ import annotations

import argparse
import socket
import sys
import time

IAC, DONT, DO, WONT, WILL, SB, SE = 255, 254, 253, 252, 251, 250, 240
ECHO, SGA, TTYPE, NAWS, NEW_ENVIRON, BINARY = 1, 3, 24, 31, 39, 0


def event(name: str, detail: str = "") -> None:
    print(f"EVENT {name} {detail}".rstrip(), flush=True)


class Reader:
    """Splits the client's bytes into data and Telnet commands."""

    def __init__(self, conn: socket.socket) -> None:
        self.conn = conn
        self.buffer = b""
        self.data = b""
        self.commands: list[tuple[int, int]] = []
        self.subs: list[bytes] = []
        self.closed = False

    def pump(self, timeout: float = 0.2) -> None:
        self.conn.settimeout(timeout)
        try:
            chunk = self.conn.recv(65536)
        except (socket.timeout, TimeoutError):
            return
        except OSError:
            self.closed = True
            return
        if not chunk:
            self.closed = True
            return
        self.buffer += chunk
        self._parse()

    def _parse(self) -> None:
        b = self.buffer
        i = 0
        while i < len(b):
            if b[i] != IAC:
                self.data += bytes([b[i]])
                i += 1
                continue
            if i + 1 >= len(b):
                break
            verb = b[i + 1]
            if verb == IAC:
                self.data += b"\xff"
                i += 2
            elif verb in (WILL, WONT, DO, DONT):
                if i + 2 >= len(b):
                    break
                self.commands.append((verb, b[i + 2]))
                name = {WILL: "WILL", WONT: "WONT", DO: "DO", DONT: "DONT"}[verb]
                event("cmd", f"{name} {b[i + 2]}")
                i += 3
            elif verb == SB:
                end = b.find(bytes([IAC, SE]), i + 2)
                if end < 0:
                    break
                body = b[i + 2:end].replace(b"\xff\xff", b"\xff")
                self.subs.append(body)
                if body[:1] == bytes([NAWS]) and len(body) == 5:
                    event("naws", f"{body[1] * 256 + body[2]}x{body[3] * 256 + body[4]}")
                elif body[:2] == bytes([TTYPE, 0]):
                    event("ttype", body[2:].decode("ascii", "replace"))
                else:
                    event("sb", body[:16].hex())
                i = end + 2
            else:
                i += 2
        self.buffer = b[i:]

    def line(self, timeout: float = 10.0) -> bytes | None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and not self.closed:
            for sep in (b"\r\n", b"\r\x00", b"\n"):
                pos = self.data.find(sep)
                if pos >= 0:
                    out, self.data = self.data[:pos], self.data[pos + len(sep):]
                    return out
            self.pump()
        return None


def send(conn: socket.socket, *parts: bytes | int) -> None:
    out = b""
    for p in parts:
        out += bytes([p]) if isinstance(p, int) else p
    conn.sendall(out)


def normal(conn: socket.socket) -> None:
    r = Reader(conn)
    send(conn, IAC, WILL, ECHO, IAC, WILL, SGA, IAC, DO, TTYPE, IAC, DO, NAWS)
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline and not any(c == (WILL, TTYPE) for c in r.commands):
        r.pump()
    send(conn, IAC, SB, TTYPE, 1, IAC, SE)  # SEND
    send(conn, b"login: ")
    last_naws = ""
    while True:
        line = r.line(timeout=30)
        if line is None:
            break
        text = line.decode("utf-8", "replace")
        event("line", text)
        for body in r.subs:
            if body[:1] == bytes([NAWS]) and len(body) == 5:
                last_naws = f"{body[1] * 256 + body[2]}x{body[3] * 256 + body[4]}"
        if text == "quit":
            send(conn, b"\r\ngoodbye\r\n")
            break
        if text == "size":
            send(conn, f"\r\nsize={last_naws}\r\n".encode())
            continue
        send(conn, line + f"\r\nok: {text}\r\n".encode())  # WILL ECHO: the server shows what was typed
    event("end", "normal")


def loop(conn: socket.socket) -> None:
    r = Reader(conn)
    storm = b""
    for _ in range(500):
        storm += bytes([IAC, WILL, ECHO, IAC, WONT, ECHO, IAC, DO, SGA, IAC, DONT, SGA])
    conn.sendall(storm)
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        r.pump()
    answers = len(r.commands)
    event("answers", str(answers))
    send(conn, b"ALIVE\r\n")
    line = r.line(timeout=10)
    event("line", (line or b"").decode("utf-8", "replace"))


def hostile_sb(conn: socket.socket) -> None:
    r = Reader(conn)
    big = bytes([IAC, SB, TTYPE, 0]) + b"A" * 100_000 + bytes([IAC, SE])
    conn.sendall(big)
    conn.sendall(bytes([IAC, SB, NAWS, 1, 2, IAC, 7, 9]) + b"x")  # malformed: IAC 7 inside SB
    conn.sendall(bytes([IAC, SB, 99, 1, 2, 3, IAC, SE]))  # an option that is off
    conn.sendall(b"before" + bytes([IAC]))  # IAC at the end of a chunk
    time.sleep(0.2)
    conn.sendall(bytes([IAC]) + b"after\r\nALIVE\r\n")  # completes as an escaped 0xFF
    line = r.line(timeout=10)
    event("line", (line or b"").decode("utf-8", "replace"))


def environ(conn: socket.socket) -> None:
    r = Reader(conn)
    send(conn, IAC, DO, NEW_ENVIRON)
    send(conn, IAC, SB, NEW_ENVIRON, 1, IAC, SE)  # SEND everything
    send(conn, b"ALIVE\r\n")
    line = r.line(timeout=10)
    event("line", (line or b"").decode("utf-8", "replace"))
    event("subs", str(len([s for s in r.subs if s[:1] == bytes([NEW_ENVIRON])])))


def unknown(conn: socket.socket) -> None:
    r = Reader(conn)
    supported_him = {ECHO, SGA, BINARY}
    supported_us = {SGA, BINARY, TTYPE, NAWS}
    out = b""
    for opt in range(255):
        if opt not in supported_him:
            out += bytes([IAC, WILL, opt])
        if opt not in supported_us:
            out += bytes([IAC, DO, opt])
    conn.sendall(out)
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        r.pump()
    refusals = [c for c in r.commands if c[0] in (DONT, WONT)]
    event("refusals", str(len(refusals)))
    event("expected", str(sum(1 for o in range(255) if o not in supported_him) + sum(1 for o in range(255) if o not in supported_us)))
    send(conn, b"ALIVE\r\n")
    r.line(timeout=5)


def close(conn: socket.socket) -> None:
    send(conn, b"bye\r\n")
    # An orderly close (FIN): closing with the client's negotiation still unread would send a reset instead, and a reset
    # lets the client's TCP stack drop "bye" before it is read.
    conn.shutdown(socket.SHUT_WR)
    conn.settimeout(0.3)
    try:
        while conn.recv(4096):
            pass
    except OSError:
        pass


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--scenario", default="normal")
    args = ap.parse_args()
    family = socket.AF_INET6 if ":" in args.host else socket.AF_INET
    server = socket.socket(family, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind((args.host, args.port))
    server.listen(4)
    print(f"LISTENING {server.getsockname()[1]}", flush=True)
    handlers = {"normal": normal, "loop": loop, "hostile-sb": hostile_sb, "environ": environ, "unknown": unknown, "close": close}
    connections = 2 if args.scenario == "reconnect" else 1
    for index in range(connections):
        conn, _ = server.accept()
        with conn:
            if args.scenario == "reconnect":
                if index == 0:
                    close(conn)
                else:
                    send(conn, b"second\r\n")
                    Reader(conn).line(timeout=30)
            else:
                handlers[args.scenario](conn)
    print("DONE", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
