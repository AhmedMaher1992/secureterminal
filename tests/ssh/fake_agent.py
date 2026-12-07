"""Scripted SSH agent on a Windows named pipe, for SecureTerminal's agent tests (test double, not an agent).

It speaks the OpenSSH agent protocol (draft-miller-ssh-agent) over \\\\.\\pipe\\<name>: REQUEST_IDENTITIES (11) and
SIGN_REQUEST (13) for Ed25519 keys loaded from unencrypted OpenSSH private key files; everything else gets
SSH_AGENT_FAILURE. Behaviour switches let tests script failure modes:

  --mode normal        answer everything
  --mode refuse-sign   list identities, refuse every signature
  --mode slow:MS       wait MS milliseconds before every answer
  --mode disconnect    read a request, then close the pipe without answering
  --mode garbage       answer with a frame that claims 16 MB

Every request is appended to --log as "<type>\n" so tests can see what reached the agent (and what did not).
Uses only ctypes (kernel32) and `cryptography`; one client at a time, any number of sequential clients.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import threading
import time

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.CreateNamedPipeW.restype = wt.HANDLE
k32.CreateNamedPipeW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, wt.LPVOID]
k32.ConnectNamedPipe.argtypes = [wt.HANDLE, wt.LPVOID]
k32.ReadFile.argtypes = [wt.HANDLE, wt.LPVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]
k32.WriteFile.argtypes = [wt.HANDLE, wt.LPCVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]
k32.DisconnectNamedPipe.argtypes = [wt.HANDLE]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.FlushFileBuffers.argtypes = [wt.HANDLE]

PIPE_ACCESS_DUPLEX = 3
PIPE_TYPE_BYTE = 0
PIPE_WAIT = 0
PIPE_REJECT_REMOTE_CLIENTS = 8
INVALID_HANDLE = wt.HANDLE(-1).value
ERROR_PIPE_CONNECTED = 535
LOG_LOCK = threading.Lock()

FAILURE, IDENTITIES_ANSWER, SIGN_RESPONSE = 5, 12, 14
REQUEST_IDENTITIES, SIGN_REQUEST = 11, 13


def sstr(b: bytes) -> bytes:
    return struct.pack(">I", len(b)) + b


def read_exact(h, n):
    out = b""
    while len(out) < n:
        buf = ctypes.create_string_buffer(n - len(out))
        got = wt.DWORD(0)
        if not k32.ReadFile(h, buf, n - len(out), ctypes.byref(got), None) or got.value == 0:
            return None
        out += buf.raw[: got.value]
    return out


def write_all(h, data):
    done = wt.DWORD(0)
    return k32.WriteFile(h, data, len(data), ctypes.byref(done), None) and done.value == len(data)


def load_keys(paths):
    keys = []
    for p in paths:
        with open(p, "rb") as f:
            priv = serialization.load_ssh_private_key(f.read(), password=None)
        if not isinstance(priv, Ed25519PrivateKey):
            raise SystemExit("only ed25519 keys are supported: " + p)
        raw = priv.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        blob = sstr(b"ssh-ed25519") + sstr(raw)
        keys.append((blob, priv, p.encode()))
    return keys


def answer(body, keys, mode):
    kind = body[0]
    if kind == REQUEST_IDENTITIES:
        out = bytes([IDENTITIES_ANSWER]) + struct.pack(">I", len(keys))
        for blob, _, comment in keys:
            out += sstr(blob) + sstr(comment)
        return out
    if kind == SIGN_REQUEST and mode != "refuse-sign":
        n = struct.unpack(">I", body[1:5])[0]
        blob = body[5 : 5 + n]
        m = struct.unpack(">I", body[5 + n : 9 + n])[0]
        data = body[9 + n : 9 + n + m]
        for kblob, priv, _ in keys:
            if kblob == blob:
                sig = sstr(b"ssh-ed25519") + sstr(priv.sign(data))
                return bytes([SIGN_RESPONSE]) + sstr(sig)
    return bytes([FAILURE])


def serve(args):
    keys = load_keys(args.key)
    name = "\\\\.\\pipe\\" + args.pipe
    mode = args.mode
    delay = int(mode.split(":")[1]) / 1000.0 if mode.startswith("slow:") else 0.0
    def instance():
        h = k32.CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                 255, 65536, 65536, 0, None)
        if h == INVALID_HANDLE or h is None:
            raise SystemExit("CreateNamedPipe failed: %d" % ctypes.get_last_error())
        return h

    h = instance()
    print("READY " + name, flush=True)
    while True:
        if not k32.ConnectNamedPipe(h, None) and ctypes.get_last_error() != ERROR_PIPE_CONNECTED:
            k32.CloseHandle(h)
            h = instance()
            continue
        client, h = h, instance()  # the next client always finds a listening instance
        threading.Thread(target=handle, args=(client, keys, mode, delay, args.log), daemon=True).start()


def handle(h, keys, mode, delay, log):
    try:
        while True:
            head = read_exact(h, 4)
            if head is None:
                break
            n = struct.unpack(">I", head)[0]
            body = read_exact(h, n) if 0 < n <= 262144 else None
            if body is None:
                break
            if log:
                with LOG_LOCK, open(log, "a") as f:
                    f.write("%d\n" % body[0])
            if mode == "disconnect":
                break
            if delay:
                time.sleep(delay)
            if mode == "garbage":
                write_all(h, struct.pack(">I", 16 * 1024 * 1024) + b"\x0c")
                break
            reply = answer(body, keys, mode)
            if not write_all(h, struct.pack(">I", len(reply)) + reply):
                break
    finally:
        k32.FlushFileBuffers(h)
        k32.DisconnectNamedPipe(h)
        k32.CloseHandle(h)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--pipe", required=True, help="pipe name without the \\\\.\\pipe\\ prefix")
    ap.add_argument("--key", action="append", default=[], help="unencrypted OpenSSH ed25519 private key file")
    ap.add_argument("--mode", default="normal")
    ap.add_argument("--log")
    serve(ap.parse_args())
    sys.exit(0)
