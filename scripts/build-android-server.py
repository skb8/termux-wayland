#!/usr/bin/env python3
"""Build a self-contained Android compositor for an APK's jniLibs and assets."""

import argparse
import gzip
import hashlib
import os
import re
import shlex
import shutil
import subprocess
import tempfile
import urllib.request
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile


ROOT = Path(__file__).resolve().parents[1]
TERMUX_PREFIX = Path("data/data/com.termux/files/usr")
MIRRORS = (
    "https://packages.termux.dev/apt",
    "https://mirrors.de.sahilister.net/termux",
)
KEY_URL = ("https://raw.githubusercontent.com/termux/termux-packages/"
           "b56f93df91fbf9ce6a0aa98f06fe9b504e21f594/packages/termux-keyring/termux-autobuilds.gpg")
KEY_FINGERPRINT = "CC72CF8BA7DBFA0182877D045A897D96E57CF20C"
ARCHITECTURES = {
    "arm64-v8a": ("aarch64", "aarch64-linux-android"),
    "armeabi-v7a": ("arm", "armv7a-linux-androideabi"),
    "x86": ("i686", "i686-linux-android"),
    "x86_64": ("x86_64", "x86_64-linux-android"),
}
MAIN_PACKAGES = ("libwayland", "libffi", "libandroid-support")
X11_PACKAGES = ("libxkbcommon", "xkeyboard-config")
LIBRARIES = {
    "libwayland-server.so": "libtw-wayland-server.so",
    "libxkbcommon.so": "libtw-xkbcommon.so",
    "libffi.so": "libtw-ffi.so",
    "libandroid-support.so": "libtw-android-support.so",
}
ANDROID_LIBRARIES = {"libc.so", "libm.so", "libdl.so", "liblog.so"}


def run(*arguments, **kwargs):
    return subprocess.run(arguments, check=True, **kwargs)


def download(url):
    with urllib.request.urlopen(url, timeout=60) as response:
        return response.read()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def verified_download(url, checksum):
    data = download(url)
    if digest(data) != checksum:
        raise ValueError(f"Checksum mismatch: {url}")
    return data


def package_index(root, keyring, repository, distribution, architectures):
    failure = None
    for mirror in MIRRORS:
        base = f"{mirror}/{repository}"
        distribution_url = f"{base}/dists/{distribution}"
        try:
            signed = root / "InRelease"
            signed.write_bytes(download(f"{distribution_url}/InRelease"))
            verified = root / "Release"
            verified.unlink(missing_ok=True)
            result = run("gpgv", "--status-fd=1", "--keyring", keyring, "--output", verified,
                         signed, capture_output=True, text=True)
            if f"[GNUPG:] VALIDSIG {KEY_FINGERPRINT} " not in result.stdout:
                raise ValueError(f"Unexpected signing key for {base}")
            hashes = {}
            sha256 = verified.read_text().split("\nSHA256:\n", 1)[1]
            for line in sha256.splitlines():
                if not line.startswith(" "):
                    break
                checksum, _, name = line.split()
                hashes[name] = checksum
            packages = {}
            for architecture in architectures:
                path = f"main/binary-{architecture}/Packages.gz"
                raw = verified_download(f"{distribution_url}/{path}", hashes[path])
                entries = {}
                for stanza in gzip.decompress(raw).decode().split("\n\n"):
                    fields = dict(line.split(": ", 1) for line in stanza.splitlines()
                                  if ": " in line and not line.startswith(" "))
                    if "Package" in fields:
                        entries[fields["Package"]] = fields
                packages[architecture] = entries
            return base, packages
        except (OSError, ValueError, IndexError, KeyError, subprocess.CalledProcessError) as error:
            failure = error
    raise RuntimeError(f"Could not verify {repository} package indexes") from failure


def unpack_packages(root, destination, architecture, index, packages):
    mirror, entries = index
    for name in packages:
        package = entries[architecture][name]
        relative = package["Filename"]
        if not relative.startswith("pool/") or ".." in Path(relative).parts:
            raise ValueError(f"Invalid package path: {relative}")
        checksum = package["SHA256"]
        if not re.fullmatch(r"[a-f0-9]{64}", checksum):
            raise ValueError(f"Invalid package checksum: {name}")
        archive = root / f"{checksum}.deb"
        if not archive.exists():
            archive.write_bytes(verified_download(f"{mirror}/{relative}", checksum))
        run("dpkg-deb", "--extract", archive, destination)


def rewrite_dependencies(binary, readelf, library_name=None):
    dependencies = run(readelf, "-d", binary, capture_output=True, text=True).stdout
    needed = re.findall(r"Shared library: \[([^\]]+)\]", dependencies)
    unsupported = set(needed) - ANDROID_LIBRARIES - LIBRARIES.keys()
    if unsupported:
        raise ValueError(f"Unbundled libraries for {binary.name}: {sorted(unsupported)}")

    arguments = ["patchelf", "--page-size", "16384", "--set-rpath", "$ORIGIN"]
    if library_name:
        arguments += ["--set-soname", library_name]
    for name in needed:
        if name in LIBRARIES:
            arguments += ["--replace-needed", name, LIBRARIES[name]]
    run(*arguments, binary)


def build_server(root, output, toolchain, abi, indexes):
    architecture, target = ARCHITECTURES[abi]
    work = root / abi
    work.mkdir()
    sysroot = work / "packages"
    for index, package_names in indexes:
        unpack_packages(root, sysroot, architecture, index, package_names)

    prefix = sysroot / TERMUX_PREFIX
    libraries = prefix / "lib"
    build = work / "build"
    protocols = os.environ.get("PROTOCOLS_DIR") or run(
        "pkg-config", "--variable=pkgdatadir", "wayland-protocols", capture_output=True, text=True
    ).stdout.strip()
    if not protocols:
        raise ValueError("Install the host wayland-protocols package or set PROTOCOLS_DIR")
    compiler = shlex.join([str(toolchain / "bin/clang"), f"--target={target}26"])
    run("make", "-C", ROOT, f"BUILD={build}", f"CC={compiler}", f"PROTOCOLS_DIR={protocols}",
        f"LDFLAGS=-Wl,-z,max-page-size=16384 -Wl,-rpath-link,{libraries}",
        env={**os.environ, "PKG_CONFIG_PATH": "", "PKG_CONFIG_SYSROOT_DIR": str(sysroot),
             "PKG_CONFIG_LIBDIR": str(libraries / "pkgconfig")})

    destination = output / "jniLibs" / abi
    destination.mkdir(parents=True, exist_ok=True)
    readelf = toolchain / "bin/llvm-readelf"
    executable = destination / "libtermux-wayland-server.so"
    shutil.copyfile(build / "termux-wayland", executable)
    executable.chmod(0o755)
    rewrite_dependencies(executable, readelf)
    for original, bundled in LIBRARIES.items():
        binary = destination / bundled
        shutil.copyfile(libraries / original, binary)
        rewrite_dependencies(binary, readelf, bundled)

    return prefix


def package_assets(prefix, output):
    assets = output / "assets" / "wayland"
    licenses = assets / "licenses"
    licenses.mkdir(parents=True, exist_ok=True)
    for package in MAIN_PACKAGES + X11_PACKAGES:
        for notice in sorted((prefix / "share/doc" / package).glob("*")):
            if notice.is_file() and (notice.name == "copyright" or notice.name.lower().startswith("license")):
                shutil.copyfile(notice, licenses / f"{package}-{notice.name}")

    xkb = prefix / "share/xkeyboard-config-2"
    if not (xkb / "rules/evdev").is_file():
        xkb = prefix / "share/X11/xkb"
    if not (xkb / "rules/evdev").is_file():
        raise FileNotFoundError("XKB rules were missing from xkeyboard-config")
    archive = assets / "xkb.zip"
    with ZipFile(archive, "w", ZIP_DEFLATED) as bundle:
        for path in sorted(xkb.rglob("*")):
            if path.is_file():
                bundle.write(path, path.relative_to(xkb).as_posix())
    (assets / "xkb-version.txt").write_text(digest(archive.read_bytes()) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ndk", required=True, type=lambda path: Path(path).resolve())
    parser.add_argument("--output", required=True, type=lambda path: Path(path).resolve())
    parser.add_argument("--abi", choices=ARCHITECTURES, action="append")
    args = parser.parse_args()
    toolchain, = (args.ndk / "toolchains/llvm/prebuilt").glob("*")
    abis = args.abi or list(ARCHITECTURES)
    architectures = [ARCHITECTURES[abi][0] for abi in abis]
    with tempfile.TemporaryDirectory(prefix="wayland-android-") as directory:
        root = Path(directory)
        keyring = root / "termux-autobuilds.gpg"
        keyring.write_bytes(download(KEY_URL))
        main_index = package_index(root, keyring, "termux-main", "stable", architectures)
        x11_index = package_index(root, keyring, "termux-x11", "x11", architectures)
        indexes = ((main_index, MAIN_PACKAGES), (x11_index, X11_PACKAGES))
        for abi in abis:
            prefix = build_server(root, args.output, toolchain, abi, indexes)
        package_assets(prefix, args.output)


if __name__ == "__main__":
    main()
