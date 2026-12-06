import argparse
import os
import re
import select
import socket
import stat
import struct
import subprocess
import tempfile
import time
from contextlib import contextmanager
from pathlib import Path


@contextmanager
def process(command, env, stdin=None):
    child = subprocess.Popen(command, stdin=stdin, stdout=subprocess.PIPE, env=env)
    try:
        yield child
    finally:
        child.terminate()
        child.wait(timeout=5)
        child.stdout.close()
        if child.stdin is not None:
            child.stdin.close()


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


def connect(port, token, *, automatic=False):
    stream = socket.create_connection(("127.0.0.1", port), timeout=5)
    # The protocol parser must work when a token spans several TCP reads.
    stream.sendall((b"!" if automatic else b"") + token[:8])
    stream.sendall(token[8:])
    return stream


def packet(stream):
    kind, a, b = struct.unpack("!III", stream.read(12))
    if kind == 2:
        width, height, hot_x, hot_y = struct.unpack("!IIii", stream.read(16))
        pixels = b"" if width == 0xFFFFFFFF else stream.read(width * height * 4)
        return kind, (a, b, width, height, hot_x, hot_y, pixels)
    if kind == 3:
        return kind, (a, b, struct.unpack("!I", stream.read(4))[0])
    assert kind == 1, kind
    pixels = stream.read(a * b * 4)
    assert len(pixels) == a * b * 4
    return kind, (a, b, pixels)


def frame(stream):
    for _ in range(12):
        kind, payload = packet(stream)
        if kind == 1:
            return payload
    raise AssertionError("No frame after cursor updates")


def cursor(stream, matches):
    for _ in range(12):
        kind, payload = packet(stream)
        if kind == 2 and matches(payload):
            return payload
    raise AssertionError("Did not receive the expected cursor update")


def rendered_frame(stream, width, height):
    blue = bytes.fromhex("2468b2ff")
    orange = bytes.fromhex("b26424ff")
    for _ in range(12):
        w, h, pixels = frame(stream)
        if (w, h) == (width, height) and pixels[:4] == blue and pixels[-4:] == orange:
            return
    raise AssertionError(f"Did not receive the Wayland client frame at {width}×{height}")


def output_limits(stream):
    for _ in range(12):
        kind, payload = packet(stream)
        if kind == 3:
            return payload
    raise AssertionError("Did not receive output limits")


def send(peer, *events):
    peer.sendall(b"".join(struct.pack("!Iiii", *event) for event in events))


def test_embedded(server):
    with tempfile.TemporaryDirectory() as first, tempfile.TemporaryDirectory() as second:
        common = dict(os.environ, TERMUX_WAYLAND_EMBEDDED="1", TERMUX_WAYLAND_SOCKET="wayland-4",
                      XKB_DEFAULT_LAYOUT="us")
        wanted = [r"WAYLAND_DISPLAY=wayland-4", r"Server proof: [0-9a-f]{32}",
                  r"Connection code: \d+:[0-9a-f]{32}"]
        with process([server], dict(common, XDG_RUNTIME_DIR=first), stdin=subprocess.PIPE) as left, \
             process([server], dict(common, XDG_RUNTIME_DIR=second), stdin=subprocess.PIPE) as right:
            for child in (left, right):
                output = lines(child, wanted)
                proof = next(line.split(": ", 1)[1] for line in output if line.startswith("Server proof: "))
                port, token = next(line.split(": ", 1)[1] for line in output
                                   if line.startswith("Connection code: ")).split(":")
                with connect(int(port), token.encode(), automatic=True) as peer, peer.makefile("rb") as stream:
                    assert stream.read(len(proof)) == proof.encode()
                    assert frame(stream)[:2] == (960, 540)

            left.stdin.close()
            assert left.wait(timeout=5) == 0
            assert not (Path(first) / "wayland-4").exists()
            assert right.poll() is None
            assert (Path(second) / "wayland-4").is_socket()
            right.stdin.close()
            assert right.wait(timeout=5) == 0
    print("Embedded display authentication, isolation, and parent lifetime checks passed")


def test_wayland(server, client):
    with tempfile.TemporaryDirectory() as runtime:
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime, XKB_DEFAULT_LAYOUT="us")
        with process([server], env) as compositor:
            info = lines(compositor, [r"WAYLAND_DISPLAY=.+", r"Connection code: [0-9]+:[0-9a-f]{32}"])
            env["WAYLAND_DISPLAY"] = info[0].split("=")[1]
            port, token = info[1].split()[-1].split(":")
            port, token = int(port), token.encode()
            for automatic in (False, True):
                with connect(port, b"z" * 32, automatic=automatic) as wrong:
                    assert wrong.recv(1) == b"", "Invalid token was accepted"

            with connect(port, token, automatic=True) as peer, peer.makefile("rb") as stream:
                proof = stream.read(32)
                assert re.fullmatch(rb"[0-9a-f]{32}", proof) and proof != token

                frame(stream)
                send(peer, (12, 0, 0, 0))
                x, y, width, height, hot_x, hot_y, pixels = cursor(stream, lambda update: True)
                assert (x, y, hot_x, hot_y) == (32767, 32767, 0, 0)
                assert width > 0 and height > 0 and any(pixels[3::4])

                with process([client], env) as wayland:
                    shape, desktop_frame = None, False
                    seen = []
                    for _ in range(12):
                        try:
                            kind, update = packet(stream)
                        except TimeoutError as failure:
                            raise AssertionError(f"Expected desktop and cursor packets, received {seen}") from failure
                        seen.append((kind, *update[:-1], update[-1][:4].hex()))
                        if kind == 2 and update[2:6] == (4, 3, 1, 2):
                            shape = update
                        elif kind == 1:
                            w, h, pixels = update
                            desktop_frame |= (w, h) == (960, 540) and pixels[:4] == bytes.fromhex("2468b2ff")
                        if shape and desktop_frame:
                            break
                    assert shape and desktop_frame, f"Expected desktop and cursor packets, received {seen}"
                    assert shape[-1][:8] == bytes.fromhex("3020108000000000")
                    assert shape[-1][-4:] == bytes.fromhex("305090ff")
                    lines(wayland, ["keymap", "configure 960 540", "frame done"])
                    send(peer, (1, 480, 320, 0))
                    rendered_frame(stream, 480, 320)

                    send(peer, (2, 32768, 32768, 0))
                    cursor(stream, lambda update: update[:3] == (32768, 32768, 0xFFFFFFFF))
                    send(peer, (3, 273, 1, 0), (3, 273, 0, 0))
                    cursor(stream, lambda update: update[2:4] == (0, 0))

                    send(peer, (3, 272, 1, 0), (3, 272, 0, 0), (4, 0, 24, 1),
                         (5, 2, 1000, 1000), (5, 8, 50000, 50000),
                         (6, 2, 2000, 2000), (7, 2, 2000, 2000), (9, 30, 1, 0),
                         (11, 48, 1, 0), (10, 0, 0, 0))
                    lines(wayland, ["pointer 239 159", "button 272 1", "button 272 0", "scroll 0 24",
                                    "touch down 2", "touch down 8", "touch move 2", "touch up 2",
                                    "key 30 1", "key 30 0", "key 42 1", "key 48 1",
                                    "key 48 0", "key 42 0", "touch cancel"])
                    codepoints = [ord(character) for character in "Яé漢🙂"]
                    for codepoint in codepoints + [codepoints[0]]:
                        send(peer, (14, codepoint, 0, 0))
                        lines(wayland, [re.escape(f"text U+{codepoint:04X}")])

                    send(peer, (13, 0, 0, 0))
                    assert output_limits(stream) == (4096, 4096, 3840 * 2160)
                    send(peer, (1, 1080, 2304, 0))
                    rendered_frame(stream, 1080, 2304)

                    send(peer, (9, 29, 1, 0))
                    lines(wayland, ["key 29 1"])
                    peer.shutdown(socket.SHUT_RDWR)
                    lines(wayland, ["key 29 0"])
                    with connect(port, token, automatic=True) as resumed, resumed.makefile("rb") as stream:
                        assert stream.read(32) == proof, "Server proof changed within the same session"
                        rendered_frame(stream, 450, 960)

    print("Wayland frame, resize, cursor, input, mutual authentication, and reconnect checks passed")


def x11_frame(stream, width, height):
    color = bytes.fromhex("1964cdff")
    for _ in range(12):
        w, h, pixels = frame(stream)
        if (w, h) == (width, height) and pixels[:4] == color and pixels[-4:] == color:
            return
    raise AssertionError(f"X11 did not fill the output at {width}×{height}")


def x11_start_must_fail(server, display, env):
    result = subprocess.run([server, display], env=env, capture_output=True, timeout=5)
    assert result.returncode != 0 and b"Connection code:" not in result.stdout, result


def leave_stale_x11_socket(server, display, pathname, env):
    pathname.parent.mkdir(mode=0o1777, exist_ok=True)
    with pathname.open("x") as file:
        file.write("keep")
    try:
        x11_start_must_fail(server, display, env)
        assert pathname.read_text() == "keep"
    finally:
        pathname.unlink()

    with socket.socket(socket.AF_UNIX) as abstract:
        abstract.bind("\0" + str(pathname))
        abstract.listen()
        x11_start_must_fail(server, display, env)
        assert not pathname.exists()

    # A different X server need not participate in our per-display lock.
    with socket.socket(socket.AF_UNIX) as held:
        held.bind(str(pathname))
        pathname.chmod(0o600)
        held.listen()
        inode = pathname.stat().st_ino
        x11_start_must_fail(server, display, env)
        assert pathname.stat().st_ino == inode
    # The closed listener leaves a private socket on disk, just like an abrupt stop.


def test_x11(server):
    display = ":117"
    pathname = Path("/tmp/.X11-unix/X117")
    with tempfile.TemporaryDirectory() as runtime:
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime, XKB_DEFAULT_LAYOUT="us", DISPLAY=display)
        env.pop("XAUTHORITY", None)
        leave_stale_x11_socket(server, display, pathname, env)
        with process([server, display], env) as compositor:
            info = lines(compositor, [r"Connection code: [0-9]+:[0-9a-f]{32}", f"DISPLAY={display}"])
            assert info[1] == f"DISPLAY={display}" and info[2].startswith("Connection code: ")
            assert stat.S_IMODE(pathname.stat().st_mode) == 0o600

            with socket.socket(socket.AF_UNIX) as abstract:
                try:
                    abstract.connect("\0" + str(pathname))
                except ConnectionRefusedError:
                    pass
                else:
                    raise AssertionError("Xwayland also opened an abstract X11 socket")

            x11_start_must_fail(server, display, env)
            subprocess.run(["xdpyinfo"], env=env, stdout=subprocess.DEVNULL, check=True, timeout=5)

            port, token = next(line.split()[-1].split(":") for line in info if line.startswith("Connection code:"))
            with connect(int(port), token.encode()) as peer, peer.makefile("rb") as stream:
                subprocess.run(["xsetroot", "-solid", "#1964cd"], env=env, check=True, timeout=5)
                x11_frame(stream, 960, 540)

                # Xwayland must expose the updated Unicode keysym to X11 clients too.
                send(peer, (14, ord("Я"), 0, 0))
                deadline = time.monotonic() + 5
                while True:
                    mapping = subprocess.check_output(["xmodmap", "-pk"], env=env, text=True, timeout=5)
                    if "Cyrillic_YA" in mapping:
                        break
                    if time.monotonic() >= deadline:
                        raise AssertionError("Xwayland did not expose the Cyrillic keysym")
                    time.sleep(0.05)

                send(peer, (13, 0, 0, 0))
                assert output_limits(stream) == (4096, 4096, 3840 * 2160)
                for width, height in [(440, 920), (1200, 480), (1080, 2304), (2400, 1080)]:
                    send(peer, (1, width, height, 0))
                    x11_frame(stream, width, height)
                    dimensions = subprocess.check_output(["xdpyinfo"], env=env, text=True, timeout=5)
                    assert re.search(rf"dimensions:\s+{width}x{height} pixels", dimensions), dimensions

        assert not pathname.exists(), "X11 socket survived server shutdown"

    print("Xwayland native modes, stale socket recovery, live display protection, and cleanup checks passed")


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
        test_embedded(args.server)
    else:
        parser.error("a Wayland client is required without --x11")
