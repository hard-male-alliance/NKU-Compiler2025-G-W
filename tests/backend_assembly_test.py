"""Exercise both native selectors even on hosts without Linux cross runtimes."""

from __future__ import annotations

import argparse
import re
import subprocess
import tempfile
from pathlib import Path

from lab5_test import build

PROGRAM = """
    int a0[65537];
    float scale[3] = { -0.0, 0.125, -3.25 };
    int x29(int i) {
        if (i <= 0) return 7;
        return i + x29(i - 1);
    }
    void update(tensor int x[]) { x = x + 1; }
    int main() {
        int n = getint(), x = 1, y = 2;
        for (int i = 0; i < n; i = i + 1) {
            int temp = x; x = y; y = temp;
            if (i % 7 == 0) x = x + x29(i);
        }
        tensor int v[4] = {x, y};
        update(v);
        a0[65536] = v[0] + scale[n % 3];
        return a0[65536] + v[1];
    }
"""


def assemble(clang: str, arch: str, source: Path, work: Path) -> None:
    flags = ["-march=rv64gc", "-mabi=lp64d"] if arch == "riscv64" else []
    obj = work / f"{arch}.o"
    build([clang, f"--target={arch}-linux-gnu", *flags, "-c", str(source), "-o", str(obj)], work)
    data = obj.read_bytes()
    machine = {"aarch64": 183, "riscv64": 243}
    if not data.startswith(b"\x7fELF\x02\x01") or int.from_bytes(data[18:20], "little") != machine[arch]:
        raise RuntimeError(f"{arch}: wrong ELF machine or class")
    if len(data) >= 65537 * 4:
        raise RuntimeError(f"{arch}: zero-filled array materialized in the file")


def main() -> None:
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--compiler", required=True, type=Path)
    cli.add_argument("--work-dir", required=True, type=Path)
    cli.add_argument("--clang")
    args = cli.parse_args()
    with tempfile.TemporaryDirectory(dir=args.work_dir.resolve()) as tmp:
        work = Path(tmp)
        targets = build([args.clang, "--print-targets"], work) if args.clang else ""
        src = work / "native input.sy"
        src.write_text(PROGRAM, encoding="utf-8")
        base = [str(args.compiler.resolve()), "-S", "-O2", str(src)]
        for arch, alias in [("riscv64", []), ("aarch64", ["-march", "armv8"])]:
            out = work / f"{arch}.s"
            build([*base, f"-march={arch}", "-o", str(out)], work)
            asm = build([*base, *alias], work)
            if asm != out.read_text(encoding="utf-8"):
                raise RuntimeError(f"{arch}: target alias or stdout differs from file output")
            if "main:" not in asm or ".bss" not in asm or "llvm." in asm:
                raise RuntimeError(f"{arch}: incomplete target lowering")
            if re.search(rf"^\s*{arch}\s+-", targets, re.MULTILINE):
                assemble(args.clang, arch, out, work)
        bad = subprocess.run(
            [*base, "-march", "missing-target"], cwd=work, text=True, capture_output=True, timeout=5, check=False
        )
        if bad.returncode != 1 or bad.stdout or "Unknown target: missing-target" not in bad.stderr:
            raise RuntimeError(f"Unknown target diagnostics: {bad}")


if __name__ == "__main__":
    main()
