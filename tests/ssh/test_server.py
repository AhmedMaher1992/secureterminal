#!/usr/bin/env python3
"""Scriptable SSH server used only by the automated SSH integration tests.

It is a test double, not a real shell: it accepts the credentials given on the command line,
allocates a PTY, and implements a few commands so the client side (authentication, host keys,
PTY, resize, flow control, disconnect handling) can be verified deterministically.

    python test_server.py --port 0 --host-key hostkey --password <pw> --user tester

Prints "LISTENING <port>" on stdout when ready. Requires asyncssh (a dev/test dependency only).

Shell commands (type the line, finish with Enter):
    size          print the PTY size the client requested / last reported
    term          print the TERM the client requested
    exit <n>      close the session with exit status n
    flood <n>     write n numbered lines (exercises flow control)
    bytes <n>     write n bytes of 'x' then newline
    drop          abort the TCP connection without any SSH goodbye
    <anything>    echoed as "GOT:<text>"

Forwarding (Phase 7): --forwarding allows direct-tcpip (-L, -D, jump hosts) and tcpip-forward (-R);
--no-direct / --no-remote-forward refuse one of them. Several instances with different host keys, ports and users form a jump-host topology.

SFTP (Phase 6): with --sftp-root DIR the "sftp" subsystem serves DIR (chroot). Deterministic fault injection by name:
    denied*       every operation on a path with a component starting "denied" -> permission denied
    fail_read*    reading such a file fails after the first chunk (remote I/O error)
    drop_after*   reading such a file aborts the TCP connection once 256 KiB were served
    linkhost/     a directory that also lists a synthetic symlink "linkdir" (stored target ".", resolves to the directory itself)
    --sftp-delay-ms N  adds N ms to every read/write (throttling, for cancellation tests)
"""
import argparse
import asyncio
import os

import asyncssh


def parse_args():
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=0)
    p.add_argument("--host-key", required=True, help="path of the host key (created if missing)")
    p.add_argument("--host-key-type", default="ssh-ed25519", help="algorithm used when creating the key")
    p.add_argument("--user", default="tester")
    p.add_argument("--password", default=None, help="enable password authentication with this password")
    p.add_argument("--kbdint", action="store_true", help="enable keyboard-interactive (verification code 123456)")
    p.add_argument("--authorized-keys", default=None, help="authorized_keys file for public-key authentication")
    p.add_argument("--sftp-root", default=None, help="serve this directory over SFTP (chroot)")
    p.add_argument("--sftp-delay-ms", type=int, default=0, help="delay added to every SFTP read/write")
    p.add_argument("--screen", default=None, help="file whose content a shell session shows instead of READY (screenshot gallery)")
    p.add_argument("--forwarding", action="store_true", help="allow direct-tcpip (client -L/-D, jump hosts) and tcpip-forward (-R)")
    p.add_argument("--no-remote-forward", action="store_true", help="with --forwarding: refuse tcpip-forward requests")
    p.add_argument("--no-direct", action="store_true", help="with --forwarding: refuse direct-tcpip channel requests")
    return p.parse_args()


class TestServer(asyncssh.SSHServer):
    def __init__(self, args):
        self._args = args

    def begin_auth(self, username):
        return True

    def password_auth_supported(self):
        return self._args.password is not None

    def validate_password(self, username, password):
        return username == self._args.user and password == self._args.password

    def connection_requested(self, dest_host, dest_port, orig_host, orig_port):
        # True = asyncssh connects to the destination itself; a refused destination becomes a channel open failure.
        return bool(self._args.forwarding) and not self._args.no_direct

    def server_requested(self, listen_host, listen_port):
        return bool(self._args.forwarding) and not self._args.no_remote_forward

    def kbdint_auth_supported(self):
        return self._args.kbdint

    def get_kbdint_challenge(self, username, lang, submethods):
        return ("Test login", "Answer both prompts", "en-US",
                [("Confirm user name: ", True), ("Verification code: ", False)])

    def validate_kbdint_response(self, username, responses):
        return username == self._args.user and len(responses) == 2 and responses[0] == username and responses[1] == "123456"



def _is_denied(path):
    return any(part.startswith(b"denied") for part in path.split(b"/"))


class TestSFTPServer(asyncssh.SFTPServer):
    """SFTP over a chroot with deterministic fault injection (see the module docstring)."""

    def __init__(self, chan, root, delay_ms):
        super().__init__(chan, chroot=os.fsencode(root))
        self._chan_ref = chan
        self._delay = delay_ms / 1000.0
        self._served = {}

    @staticmethod
    def _synthetic_link(path):
        return os.path.basename(path.rstrip(b"/")) == b"linkdir" and os.path.basename(os.path.dirname(path.rstrip(b"/"))) == b"linkhost"

    def _check(self, path):
        if _is_denied(path):
            raise asyncssh.SFTPPermissionDenied("denied")

    async def open(self, path, pflags, attrs):
        self._check(path)
        return super().open(path, pflags, attrs)

    async def read(self, file_obj, offset, size):
        if self._delay:
            await asyncio.sleep(self._delay)
        raw = getattr(file_obj, "name", b"")
        name = os.path.basename(os.fsencode(raw)) if isinstance(raw, (bytes, str)) else b""
        key = id(file_obj)
        served = self._served.get(key, 0)
        if name.startswith(b"fail_read") and offset > 0:
            raise asyncssh.SFTPFailure("injected read failure")
        if name.startswith(b"drop_after") and served >= 256 * 1024:
            self._chan_ref.get_connection().abort()
            raise asyncssh.SFTPFailure("dropped")
        data = super().read(file_obj, offset, size)
        self._served[key] = served + len(data)
        return data

    async def write(self, file_obj, offset, data):
        if self._delay:
            await asyncio.sleep(self._delay)
        return super().write(file_obj, offset, data)

    async def scandir(self, path):
        self._check(path)
        async for entry in super().scandir(path):
            yield entry
        if os.path.basename(path.rstrip(b"/")) == b"linkhost":
            attrs = asyncssh.SFTPAttrs(permissions=0o120777, size=1, mtime=1700000000, atime=1700000000, uid=1000, gid=1000)
            yield asyncssh.SFTPName(b"linkdir", b"lrwxrwxrwx 1 user group 1 Nov 14 2023 linkdir", attrs)
            # Names that are legal on a POSIX server but dangerous as Windows file names: a client must skip them.
            for evil in (b"..\\escape.txt", b"CON", b"stream:ads", b"trailingdot."):
                reg = asyncssh.SFTPAttrs(permissions=0o100644, size=3, mtime=1700000000, atime=1700000000, uid=1000, gid=1000)
                yield asyncssh.SFTPName(evil, b"-rw-r--r-- 1 user group 3 Nov 14 2023 " + evil, reg)

    async def stat(self, path):
        self._check(path)
        if self._synthetic_link(path):
            return super().stat(os.path.dirname(path.rstrip(b"/")) or b"/")
        return super().stat(path)

    async def lstat(self, path):
        self._check(path)
        if self._synthetic_link(path):
            return asyncssh.SFTPAttrs(permissions=0o120777, size=1, mtime=1700000000, atime=1700000000, uid=1000, gid=1000)
        return super().lstat(path)

    async def readlink(self, path):
        if self._synthetic_link(path):
            return b"."
        return super().readlink(path)

    async def mkdir(self, path, attrs):
        self._check(path)
        return super().mkdir(path, attrs)

    async def remove(self, path):
        self._check(path)
        return super().remove(path)

    async def rmdir(self, path):
        self._check(path)
        return super().rmdir(path)

    async def rename(self, oldpath, newpath):
        self._check(oldpath)
        self._check(newpath)
        return super().rename(oldpath, newpath)

SCREEN = None  # --screen: the fixed first screen of a shell session


async def handle_session(process):
    size = process.get_terminal_size()
    term = process.get_terminal_type()
    out = process.stdout
    if term is None:
        out.write("NO-PTY\r\n")
        process.exit(1)
        return
    out.write(SCREEN if SCREEN is not None else "READY\r\n")
    line = ""
    while not process.stdin.at_eof():
        try:
            data = await process.stdin.read(1)
        except asyncssh.TerminalSizeChanged as e:
            size = (e.width, e.height, e.pixwidth, e.pixheight)
            if SCREEN is None:
                out.write(f"RESIZE {e.width}x{e.height}\r\n")
            continue
        except (asyncssh.BreakReceived, asyncssh.SignalReceived):
            continue
        if not data:
            break
        if data == "\x03":
            out.write("^C\r\n")
            line = ""
            continue
        if data not in ("\r", "\n"):
            line += data
            out.write(data)
            continue
        out.write("\r\n")
        cmd = line.strip()
        line = ""
        if cmd == "size":
            out.write(f"SIZE {size[0]}x{size[1]}\r\n")
        elif cmd == "term":
            out.write(f"TERM {term}\r\n")
        elif cmd.startswith("exit"):
            parts = cmd.split()
            process.exit(int(parts[1]) if len(parts) > 1 else 0)
            return
        elif cmd.startswith("flood"):
            n = int(cmd.split()[1])
            for i in range(1, n + 1):
                out.write(f"Line {i}\r\n")
                if i % 256 == 0:
                    await out.drain()
            await out.drain()
            out.write("FLOOD-DONE\r\n")
        elif cmd.startswith("bytes"):
            n = int(cmd.split()[1])
            chunk = 16384
            while n > 0:
                m = min(n, chunk)
                out.write("x" * m)
                n -= m
                await out.drain()
            out.write("\r\nBYTES-DONE\r\n")
        elif cmd == "drop":
            process.channel.get_connection().abort()
            return
        else:
            out.write(f"GOT:{cmd}\r\n")
    process.exit(0)


async def main():
    args = parse_args()
    if args.screen:
        global SCREEN
        with open(args.screen, encoding="utf-8", newline="") as f:
            SCREEN = f.read()
    if not os.path.exists(args.host_key):
        key = asyncssh.generate_private_key(args.host_key_type)
        key.write_private_key(args.host_key)
        key.write_public_key(args.host_key + ".pub")
    kwargs = dict(
        server_host_keys=[args.host_key],
        process_factory=handle_session,
        encoding="utf-8",
        line_editor=False,  # the client's keystrokes (including Ctrl+C) arrive raw, like a real tty in raw mode
        login_timeout=30,
    )
    if args.authorized_keys:
        kwargs["authorized_client_keys"] = args.authorized_keys
    if args.sftp_root:
        kwargs["sftp_factory"] = lambda chan: TestSFTPServer(chan, args.sftp_root, args.sftp_delay_ms)
        kwargs["sftp_version"] = 3
    server = await asyncssh.create_server(lambda: TestServer(args), args.host, args.port, **kwargs)
    port = server.sockets[0].getsockname()[1]
    print(f"LISTENING {port}", flush=True)
    await server.wait_closed()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
