"""Replay the Lab4 generator on real targets or stress live ranges with --pressure."""

from __future__ import annotations

import argparse
import os
import random
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from pathlib import Path

from lab4_differential import VECTORS, execute, source
from lab5_test import ROOT, Case, Tools, build, tool


def pressure_function(seed: int) -> str:
    """Rotate two independent register banks around calls, joins and loop backedges."""
    rng = random.Random(seed)
    width = 34 + 3 * (seed % 24)

    def pick(bank: str) -> str:
        return f"{bank}{rng.randrange(width)}"

    lines = [f"int f{seed}(int n, int u) {{ int pad[95301]; pad[n*2+9] = u;"]
    for i in range(width):
        lines += [f"int x{i} = (u*{rng.randrange(1, 501)}+{i * 9011})%12209;", f"float y{i} = x{i}*0.25;"]
    lines += ["for (int i=0; i<n; i=i+1) {", "if ((u+i)%3) {"]
    for arm in range(2):
        for bank, dtype in (("x", "int"), ("y", "float")):
            order = [f"{bank}{i}" for i in range(width)]
            rng.shuffle(order)
            lines.append(f"{dtype} saved{bank} = {order[0]};")
            lines += [f"{lhs}={rhs};" for lhs, rhs in zip(order, order[1:] + [f"saved{bank}"])]
        for _ in range(width // 2):
            x = pick("x")
            lines.append(f"{x}=({pick('x')}*{rng.randrange(1, 503)}-{pick('x')}+{x})%12209;")
            lines.append(f"{pick('y')}={pick('y')}+({pick('x')}%71)*0.25;")
        lines += [
            f"{pick('x')}=touch({pick('x')}, i%5);",
            "for (int j=0; j<i%4; j=j+1) {",
            f"if ((j+{pick('x')})%3==0) continue;",
            f"{pick('y')}={pick('y')}+j*0.25;",
            f"if ({pick('x')}%5==1) break;",
            f"{pick('x')}={pick('x')}-{pick('x')}%71; }}",
            "} else {" if not arm else "}",
        ]
    lines += ["}", "int sum = pad[n*2+9];"]
    for i in range(width):
        lines.append(f"int s{i}=y{i}*4; sum=(sum*17+x{i}*{rng.randrange(1, 109)}+s{i}*11)%100000007;")
    return "\n".join([*lines, "return sum;", "}"])


def pressure(seeds: range) -> str:
    code = ["int touch(int x, int n) { if(n==0) return x; return touch(x+n,n-1); }"]
    code.extend(pressure_function(i) for i in seeds)
    code.append("int main() { int n=getint(),u=getint();")
    code.extend(f"putint(f{i}(n,u)); putch(10);" for i in seeds)
    return "\n".join([*code, "return 0; }"])


def oracle(seeds: range, args: argparse.Namespace) -> Case:
    program = pressure(seeds) if args.pressure else source(seeds)
    vectors = [(n, 873 - 181 * n) for n in range(17)] if args.pressure else list(VECTORS)
    inputs = [" ".join(map(str, v)) + "\n" for v in vectors]
    with tempfile.TemporaryDirectory(dir=args.work_dir) as tmp:
        work = Path(tmp)
        (work / "reference.c").write_text('#include "sylib.h"\n' + program, encoding="utf-8")
        build(
            [
                args.clang,
                "-std=c11",
                "-O0",
                "-ffp-contract=off",
                "-fsanitize=undefined",
                "-fno-sanitize-recover=all",
                "-I",
                str(ROOT / "lib"),
                "reference.c",
                str(args.runtime_dir / "libsysy_x86.a"),
                "-o",
                "reference",
            ],
            work,
        )
        goldens = tuple((stdin, execute(work / "reference", stdin) + "0\n") for stdin in inputs)
    return Case(f"seeds-{seeds.start}-{seeds.stop - 1}", program, goldens)


def compare(args: argparse.Namespace, drivers: list[Tools], seeds: range) -> int:
    case = oracle(seeds, args)
    for driver in drivers:
        for opt in args.opt:
            if not driver.run(case, opt):
                raise RuntimeError(
                    f"Replay with --seed {seeds.start} --count {len(seeds)} --target {driver.target} "
                    f"--opt {opt}" + (" --pressure" if args.pressure else "")
                )
    return len(seeds) * len(case.runs) * len(drivers) * len(args.opt)


def main() -> None:
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--compiler", type=Path, default=ROOT / "bin/compiler")
    cli.add_argument("--clang", default="clang")
    cli.add_argument(
        "--runtime-dir", type=Path, default=Path(os.environ.get("SYSY_RUNTIME_DIR", ROOT / ".cache/build/default/lib"))
    )
    cli.add_argument("--work-dir", type=Path, default=ROOT / ".temp/lab5")
    cli.add_argument("--target", nargs="+", choices=("aarch64", "riscv64"), default=["aarch64", "riscv64"])
    cli.add_argument("--pressure", action="store_true", help="generate wide mixed-bank loop kernels")
    cli.add_argument("--opt", type=int, nargs="+", choices=range(4), default=range(4))
    cli.add_argument("--seed", type=int, help="first seed; alone this replays one function")
    cli.add_argument("--count", type=int)
    cli.add_argument("--jobs", type=int, default=4)
    args = cli.parse_args()
    start = args.seed or 0
    count = args.count if args.count is not None else (1 if args.seed is not None else 24 if args.pressure else 512)
    if start < 0 or count <= 0 or args.jobs <= 0:
        cli.error("Use a nonnegative seed and positive count and jobs")
    args.work_dir = args.work_dir.resolve()
    args.work_dir.mkdir(exist_ok=True, parents=True)
    args.runtime_dir = args.runtime_dir.resolve()
    args.clang = tool(args.clang)
    drivers = []
    for arch in args.target:
        lib = "libsysy_aarch.a" if arch == "aarch64" else "libsysy_riscv.a"
        drivers.append(
            Tools(
                args.compiler.resolve(),
                arch,
                tool(f"{arch}-linux-gnu-gcc"),
                tool(f"qemu-{arch}"),
                args.runtime_dir / lib,
                args.work_dir,
            )
        )
    step = 4 if args.pressure else 16
    batches = [range(i, min(i + step, start + count)) for i in range(start, start + count, step)]
    with ThreadPoolExecutor(args.jobs) as pool:
        checks = sum(pool.map(partial(compare, args, drivers), batches))
    print(f"PASS seeds {start}..{start + count - 1}: {checks} native comparisons")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(str(error)) from error
