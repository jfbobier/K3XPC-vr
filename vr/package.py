"""Create the Windows VR release from a clean source tree and pinned tools."""
import argparse
import hashlib
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

VR = Path(__file__).resolve().parent
UPSTREAM = "05fe185f190fc95b6a0e067220d9052c13f07081c587c1e98ae1dc5cbfacd180"
VERSION = "1.2.1-vr.3"
FILES = (
    "Play Killzone 3 VR.cmd", "K3VR/Play.ps1", "K3VR/Prepare.ps1",
    "K3VR/Play 5090.cmd", "K3VR/Play Headset.cmd", "K3VR/Play Simulator.cmd",
    "K3VR/Set-Pose.ps1", "K3VR/Measure-VR.ps1", "K3VR/Measure VR.cmd",
    "K3VR/README.md", "K3VR/TESTS.md", "K3VR/Simulator/LICENSE",
    "K3VR/Simulator/openxr_simulator.json",
)


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def build(args):
    if sha(args.stock) != UPSTREAM:
        raise ValueError("Expected the unmodified K3XPC 1.2.1 Windows ZIP")
    args.out.mkdir(parents=True, exist_ok=True)
    archive = args.out / f"K3XPC-{VERSION}-win64.zip"
    # No recursive copy of an installation. In particular Local and userdata
    # may contain game files, generated code, saves and personal information.
    with ZipFile(archive, "w", compression=ZIP_DEFLATED, compresslevel=6) as z:
        for name in FILES:
            data = (VR / name).read_bytes()
            if name.endswith(".cmd"):
                data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            z.writestr(name, data)
        for name in ("Killzone VR Settings.exe", "Killzone VR Settings.exe.config"):
            z.write(args.launcher / name, name)
        for name in ("K3XPC.exe", "openxr_loader.dll"):
            z.write(args.build / name, "K3VR/Engine/" + name)
        z.write(args.simulator, "K3VR/Simulator/openxr_simulator.dll")
        for name in ("LICENSE", "COPYING.adoc"):
            z.write(args.xr / name, "K3VR/Engine/OpenXR/" + name)
        for path in sorted((args.xr / "LICENSES").glob("*.txt")):
            z.write(path, "K3VR/Engine/OpenXR/LICENSES/" + path.name)
        with ZipFile(args.stock) as original:
            for name in original.namelist():
                rel = name.removeprefix("K3XPC/")
                if rel.startswith(("tools/", "toolchain/", "sdk/")) or rel == "THIRD_PARTY.txt":
                    z.writestr("K3VR/Engine/" + rel, original.read(name))

    with ZipFile(archive) as z:
        for name in ("tools/ppurecomp.exe", "toolchain/llvm/bin/clang-cl.exe",
                     "toolchain/llvm/bin/lld-link.exe", "sdk/lib/K3XPC.lib",
                     "sdk/game/k3xpc_game.def", "sdk/shaders/pipelines.k3x",
                     "sdk/game_k3.profdata", "OpenXR/LICENSES/Apache-2.0.txt"):
            z.getinfo("K3VR/Engine/" + name)
        if z.testzip() is not None or len(z.namelist()) != len(set(z.namelist())):
            raise ValueError("ZIP verification failed")
        print(archive, len(z.namelist()), "entries")
    checksum = sha(archive)
    archive.with_suffix(".zip.sha256").write_text(
        f"{checksum}  {archive.name}\n", encoding="ascii", newline="\n")
    print(checksum)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stock", type=Path, required=True, help="Official K3XPC-1.2.1.zip")
    parser.add_argument("--simulator", type=Path, required=True, help="Patched simulator DLL")
    parser.add_argument("--xr", type=Path, required=True, help="OpenXR-SDK source directory")
    parser.add_argument("--launcher", type=Path, default=VR.parent / "build/launcher")
    parser.add_argument("--build", type=Path, default=VR.parent / "build/xr")
    parser.add_argument("--out", type=Path, required=True)
    build(parser.parse_args())
