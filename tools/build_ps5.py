"""Baut den Emulator fuer die Original-EXE (x86-Interpreter + Win32-Nachbildung,
src/emu und src/frontend/emu_main.c) als PS5-Homebrew (ELF-Payload) fuer den
Homebrew-Launcher von ps5-payload-websrv, unter Windows ohne WSL.

    py -I tools/build_ps5.py [--exe original/GameOfRobot.exe] [--ohne-exe]

Benoetigt (Pfade per Umgebungsvariable aenderbar):
  PS5_PAYLOAD_SDK  SDK mit fertigen Bibliotheken (SDL2) aus dem pacbrew-Release
                   ps5-payload-dev.tar.gz
                   (Standard C:/Development/tools/ps5dev/opt/ps5-payload-sdk)
  LLVM_BIN         clang.exe und ld.lld.exe aus LLVM 18
                   (Standard C:/Development/tools/llvm18/bin)

Die Schalter entsprechen den SDK-Wrappern bin/prospero-clang und
bin/prospero-lld; SDL2-Bibliotheken wie in bin/sdl2-config --static-libs.

Ergebnis: build/ps5/GameOfRobot/ mit
  eboot.elf              das Programm
  sce_sys/icon0.png      Icon fuer den Launcher
  GameOfRobot.exe        die eigene Original-EXE (nur fuer sich selbst, nie weitergeben)
Den Ordner nach /data/homebrew/ (FTP) oder /homebrew/ auf einem USB-Stick
kopieren; gestartet wird ueber den websrv-Launcher.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

from make_icon import make_icon  # noqa: E402

LIBS = ["-lSDL2main", "-lSDL2", "-liconv", "-lsamplerate",
        "-lSceSystemService", "-lSceUserService", "-lScePad", "-lSceAudioOut",
        "-lSceVideoOut", "-lSceKeyboard", "-lSceImeDialog",
        "-lkernel_sys", "-lc", "-lSceLibcInternal", "-lSceNet"]


def run(cmd):
    print(">", " ".join(str(c) for c in cmd))
    subprocess.run([str(c) for c in cmd], check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(ROOT / "original" / "GameOfRobot.exe"))
    ap.add_argument("--ohne-exe", action="store_true", help="EXE nicht in den Ordner legen")
    args = ap.parse_args()

    sdk = Path(os.environ.get("PS5_PAYLOAD_SDK", "C:/Development/tools/ps5dev/opt/ps5-payload-sdk"))
    llvm = Path(os.environ.get("LLVM_BIN", "C:/Development/tools/llvm18/bin"))
    hb = sdk / "target" / "user" / "homebrew"
    for p in (llvm / "clang.exe", llvm / "ld.lld.exe", sdk / "ldscripts" / "elf_x86_64.x",
              sdk / "target" / "lib" / "crt1.o", hb / "lib" / "libSDL2.a"):
        if not p.exists():
            sys.exit(f"fehlt: {p}")

    out = ROOT / "build" / "ps5"
    obj = out / "obj"
    app = out / "GameOfRobot"
    shutil.rmtree(app, ignore_errors=True)
    obj.mkdir(parents=True, exist_ok=True)
    (app / "sce_sys").mkdir(parents=True)

    # 1. Kompilieren (wie bin/prospero-clang)
    sources = sorted((ROOT / "src" / "emu").glob("*.c"))
    sources += [ROOT / "src" / "frontend" / n for n in ("emu_main.c", "trainer.c", "map.c", "heft.c")]
    cflags = ["-target", "x86_64-sie-ps5", "-fvisibility-nodllstorageclass=default",
              "-isysroot", sdk, "-isystem", sdk / "target" / "include",
              "-fno-stack-protector", "-fno-plt", "-femulated-tls",
              "-O2", "-std=gnu99", "-Wall", "-Wextra", "-Wno-unreachable-code-generic-assoc",
              "-I", hb / "include" / "SDL2", "-D_REENTRANT", "-D_THREAD_SAFE",
              "-I", ROOT / "src" / "emu"]
    objs = []
    for src in sources:
        o = obj / (src.parent.name + "_" + src.stem + ".o")
        run([llvm / "clang.exe", *cflags, "-c", "-o", o, src])
        objs.append(o)

    # 2. Linken (wie bin/prospero-lld)
    run([llvm / "ld.lld.exe", "-m", "elf_x86_64", "-pie", f"-T{sdk / 'ldscripts' / 'elf_x86_64.x'}",
         "--eh-frame-hdr", "-z", "max-page-size=0x4000", "-mllvm", "-emulated-tls",
         "-o", app / "eboot.elf", sdk / "target" / "lib" / "crt1.o", *objs,
         f"-L{sdk / 'target' / 'lib'}", f"-L{hb / 'lib'}", *LIBS, "--hash-style=gnu"])

    # 3. Icon und Spieldaten
    make_icon(app / "sce_sys" / "icon0.png")
    if not args.ohne_exe:
        exe = Path(args.exe)
        if not exe.exists():
            sys.exit(f"EXE fehlt: {exe} (oder --ohne-exe)")
        shutil.copy(exe, app / "GameOfRobot.exe")
    print(f"\nfertig: {app}")
    for p in sorted(app.rglob("*")):
        if p.is_file():
            print(f"  {p.relative_to(app)}  ({p.stat().st_size} Bytes)")


if __name__ == "__main__":
    main()
