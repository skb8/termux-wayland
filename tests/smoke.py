import argparse
import os
import re
import select
import socket
import struct
import subprocess
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path


@contextmanager
def process(command, env):
    child = subprocess.Popen(command, stdout=subprocess.PIPE, env=env)
    try:
        yield child
    finally:
        child.terminate()
        child.wait(timeout=5)
        child.stdout.close()


def lines(child, wanted):
    deadline = time.monotonic() + 5
    seen = []
    leftover = b""
    while time.monotonic() < deadline:
        ready, _, _ = select.select([child.stdout], [], [], max(0, deadline - time.monotonic()))
        if not ready:
            break
        data = os.read(child.stdout.fileno(), 4096)
        if not data:
            break
        leftover += data
        while b"\n" in leftover:
            line, leftover = leftover.split(b"\n", 1)
            seen.append(line.decode())
        if all(any(re.fullmatch(pattern, line) for line in seen) for pattern in wanted):
            return seen
    raise AssertionError(f"Expected {wanted}, received {seen}")


def connect(port, token):
    stream = socket.create_connection(("127.0.0.1", port), timeout=5)
    # The protocol parser must work when a token spans several TCP reads.
    stream.sendall(token[:8])
    stream.sendall(token[8:])
    return stream


def frame(stream):
    kind, width, height = struct.unpack("!III", stream.read(12))
    assert kind == 1, kind
    pixels = stream.read(width * height * 4)
    assert len(pixels) == width * height * 4
    return width, height, pixels


def rendered_frame(stream, width, height):
    blue = bytes.fromhex("2468b2ff")
    orange = bytes.fromhex("b26424ff")
    for _ in range(12):
        w, h, pixels = frame(stream)
        if (w, h) == (width, height) and pixels[:4] == blue and pixels[-4:] == orange:
            return
    raise AssertionError(f"Did not receive the Wayland client frame at {width}×{height}")


def send(peer, *events):
    peer.sendall(b"".join(struct.pack("!Iiii", *event) for event in events))


def test_wayland(server, client):
    with tempfile.TemporaryDirectory() as runtime:
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime, XKB_DEFAULT_LAYOUT="us")
        with process([server], env) as compositor:
            info = lines(compositor, [r"WAYLAND_DISPLAY=.+", r"Connection code: [0-9]+:[0-9a-f]{32}"])
            env["WAYLAND_DISPLAY"] = info[0].split("=")[1]
            port, token = info[1].split()[-1].split(":")
            port, token = int(port), token.encode()
            with connect(port, b"z" * 32) as wrong:
                assert wrong.recv(1) == b"", "Invalid token was accepted"

            with process([client], env) as wayland, connect(port, token) as peer, peer.makefile("rb") as stream:
                rendered_frame(stream, 960, 540)
                lines(wayland, ["keymap", "configure 960 540", "frame done"])
                send(peer, (1, 480, 320, 0))
                rendered_frame(stream, 480, 320)
                send(peer, (2, 32768, 32768, 0), (3, 272, 1, 0), (3, 272, 0, 0),
                     (4, 0, 24, 1), (5, 2, 1000, 1000), (5, 8, 50000, 50000),
                     (6, 2, 2000, 2000), (7, 2, 2000, 2000), (9, 30, 1, 0),
                     (11, 48, 1, 0), (10, 0, 0, 0))
                lines(wayland, ["pointer 239 159", "button 272 1", "button 272 0", "scroll 0 24",
                                "touch down 2", "touch down 8", "touch move 2", "touch up 2",
                                "key 30 1", "key 30 0", "key 42 1", "key 48 1",
                                "key 48 0", "key 42 0", "touch cancel"])
                send(peer, (9, 29, 1, 0))
                lines(wayland, ["key 29 1"])
                peer.shutdown(socket.SHUT_RDWR)
                lines(wayland, ["key 29 0"])
                with connect(port, token) as resumed, resumed.makefile("rb") as stream:
                    rendered_frame(stream, 480, 320)

    print("Wayland frame, resize, input, authentication, and reconnect checks passed")


def test_x11(server):
    with tempfile.TemporaryDirectory() as runtime:
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime, XKB_DEFAULT_LAYOUT="us")
        with process([server, ":117"], env) as compositor:
            info = lines(compositor, [r"Connection code: [0-9]+:[0-9a-f]{32}",
                                      r"DISPLAY=:117", r"XAUTHORITY=.+"])
            for line in info:
                if line.startswith(("DISPLAY=", "XAUTHORITY=")):
                    name, value = line.split("=", 1)
                    env[name] = value
            port, token = next(line.split()[-1].split(":") for line in info if line.startswith("Connection code:"))

            denied = subprocess.run(["xdpyinfo"], env=dict(env, XAUTHORITY=str(Path(runtime, "empty"))),
                                    capture_output=True, timeout=5)
            assert denied.returncode != 0, "Xwayland accepted a client without the cookie"
            subprocess.run(["xdpyinfo"], env=env, stdout=subprocess.DEVNULL, check=True, timeout=5)

            with connect(int(port), token.encode()) as peer, peer.makefile("rb") as stream:
                subprocess.run(["xsetroot", "-solid", "#1964cd"], env=env, check=True, timeout=5)
                for _ in range(12):
                    width, height, pixels = frame(stream)
                    center = 4 * ((height // 2) * width + width // 2)
                    if pixels[center:center + 4] == bytes.fromhex("1964cdff"):
                        break
                else:
                    raise AssertionError("Did not receive the X11 root window frame")

        assert not Path(env["XAUTHORITY"]).exists(), "Authority file survived server shutdown"

    print("Xwayland display, X11 authorization, root-window rendering, and cleanup checks passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--x11", action="store_true")
    parser.add_argument("server", type=lambda path: str(Path(path).resolve()))
    parser.add_argument("client", nargs="?", type=lambda path: str(Path(path).resolve()))
    args = parser.parse_args()
    if args.x11:
        test_x11(args.server)
    elif args.client:
        test_wayland(args.server, args.client)
    else:
        parser.error("a Wayland client is required without --x11")
