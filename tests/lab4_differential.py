"""Compare optimized SysY with an independent C execution. Replay a function with --seed N."""

from __future__ import annotations

import argparse
import random
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from pathlib import Path

from lab4_test import ROOT, Runner, build, tool_options

# 差分测试（differential testing）让两条不同的编译路径处理同一个程序，再对照运行结果。
# 读 compare：程序正文既能当 C 读，也在本项目的 SysY 范围内。先交给 Clang 作为 C 编译，
# 再交给本项目按各档优化编译。输入相同，比较每个函数的返回值和它对全局变量 total 的影响。
# --seed 9 固定“如何拼出函数”；VECTORS 决定“给这份函数哪些输入”。两者分开才能复现同一条路。

# Input value, trip count, unconditional divisor, guarded divisor. Zero
# divisors distinguish a skipped operation from incorrect speculation.
VECTORS = (
    (0, 0, 0, 0),
    (3, 0, 0, 5),
    (1, 1, 2, 0),
    (-1, 2, -3, 0),
    (7, 3, 4, -5),
    (19, 4, -8, 2),
    (-23, 8, 31, 0),
    (39, 13, 1, -2),
    (42, 16, -1, 0),
    (-125, 11, 12, 3),
)


def function(seed: int) -> str:
    """Generate bounded arithmetic; sequence each side effect in both languages."""
    rng = random.Random(seed)

    def choice(values: str) -> str:
        return rng.choice(values.split())

    def integer() -> str:
        return str(rng.randint(1, 25))

    def operand() -> str:
        return choice("x y z a[idx] b[idx] a[1] b[3] seed i total local[2]")

    def expression() -> str:
        a, b, c = operand(), operand(), integer()
        return rng.choice(
            [
                f"({a}+{b}+{c})",
                f"({a}-{b}*{c})",
                f"({c}*{a}-{b})",
                f"twist({a},{b})",
                f"({a}/{c}+{b})",
                f"({b}%{c}-{a})",
                f"({a}*{c}+{c}*{a})",
                f"({a}+({b}=={c}))",
                f"({a}+({a}<{b}))",
                f"({b}-({a}||{b}))",
            ]
        )

    def cond() -> str:
        a, b, c = operand(), operand(), integer()
        return rng.choice([f"({a}%{c}==0)", f"({a}>{b})", f"({a}!={b})", f"({b}<0)", f"({a}%2)"])

    def change() -> str:
        dest = choice("x y z a[idx] b[idx] a[0] a[3] local[1] local[2]")
        return f"{dest}=({expression()})%251;"

    def effect() -> str:
        return f"bump({choice('a b local')},{choice('a b local')},idx,{operand()})"

    # 只从预先设计的语句形状里抽取，保留分支、提前退出、数组别名等会影响优化的组合。
    # 例如 guard 可以等于 0，原本只有 guard != 0 才做的除法若被移到判断前，就改变了行为。
    chunks = [
        f"if ({cond()}) {{ {change()} {change()} }} else {{ {change()} }}",
        f"if (({cond()} && {effect()}) || ({cond()} && {effect()})) {{ {change()} }} else {{ {change()} }}",
        f"if (guard!=0) {{ x=(x+({integer()}+seed)/guard)%251; {change()} }}",
        f"if ({cond()}) {{ {change()} continue; }}",
        f"if ({cond()} && i>n/2) {{ {change()} break; }}",
        f"for (int j=0; j<(i%3)+1; j=j+1) {{ if ({cond()}) {{ {change()} continue; }} {change()} }}",
        f"if ({cond()}) f=f+0.25; else f=f-1.5; z=z+f*4; z=z%251;",
        f"if ({cond()}) {{ if ({cond()}) {{ {change()} }} else {{ {change()} }} }} else {{ {change()} }}",
        f"if ({cond()}) {{ {effect()}; }} else {{ {change()} }}",
        f"a[idx]={integer()}; b[idx]={integer()}; a[(idx+1)%4]=a[idx]; {change()}",
        f"if ({cond()} && {cond()}) return x+y+z+total+a[0]-b[2];",
        f"if ({cond()}) {{ idx=(idx+3)%4; {change()} }} else {{ idx=(idx+1)%4; {change()} }}",
        f"int u=0; while(u<n) {{ if ({cond()}) {{ u=u+1; continue; }} if ({cond()}) break; u=u+2; }}",
    ]
    body = "\n        ".join(rng.sample(chunks, 9))
    return f"""
int f{seed}(int seed, int n, int divisor, int guard) {{
    int a[4]={{seed,1,{integer()},3}}, b[4]={{4,5,6,{integer()}}};
    int local[4]={{seed,1,2,3}};
    int x=seed, y={integer()}, z={integer()}, i=0, idx=(seed%4+4)%4;
    float f=0.5;
    if ({cond()}) {{ a[1]=7; b[2]=5; }} else {{ a[1]=7; b[2]=3; }}
    x=x+a[1]+b[2];
    while (i<n) {{
        i=i+1;
        x=(x+({integer()}*seed+{integer()})/divisor)%251;
        {body}
    }}
    return x+y*2+z*3+a[0]-b[3]+local[2]+total+(a[1]==7)+f*4;
}}
"""


def source(seeds: range) -> str:
    # main 为每个生成的函数打印一行“返回值 total”。bump 会同时改数组和全局变量，
    # 这样即使错误移动一个调用恰巧保住了返回值，也能从第二列观察到它的影响。
    code = """
int total;
int twist(int a, int b) {
    if (a<b) return (a*3+b)%251;
    return (b*3-a)%251;
}
int bump(int a[], int b[], int idx, int value) {
    a[idx]=(a[idx]+value)%251;
    b[idx]=(a[idx]-b[idx]+7)%251;
    total=(total+1+a[idx])%251;
    return a[idx]%3;
}
"""
    code += "".join(function(i) for i in seeds)
    code += "int main() {\n    int seed=getint(),n=getint(),d=getint(),e=getint();\n"
    for i in seeds:
        code += f"    total=0; putint(f{i}(seed,n,d,e)); putch(32); putint(total); putch(10);\n"
    return code + "    return 0;\n}\n"


def execute(exe: Path, stdin: str) -> str:
    result = subprocess.run(
        [str(exe)], input=stdin, text=True, capture_output=True, timeout=2, check=False, cwd=exe.parent
    )
    if result.returncode:
        raise RuntimeError(f"{exe} exited {result.returncode} on {stdin!r}\n{result.stdout}{result.stderr}")
    return result.stdout


def compare(runner: Runner, seeds: range, levels: list[int]) -> None:
    work = runner.work
    program = source(seeds)
    reference = work / "reference"
    c = work / "reference.c"
    c.write_text('#include "sylib.h"\n' + program, encoding="utf-8")
    build(
        [
            runner.clang,
            "-O0",
            "-std=c11",
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
            "-I",
            str(ROOT / "lib"),
            str(c),
            str(runner.runtime),
            "-o",
            str(reference),
        ]
    )
    inputs = [" ".join(map(str, vector)) + "\n" for vector in VECTORS]
    # oracle 是按输入查答案的表。一次算好 C 版本的结果，各优化级别都对照同一张表。
    oracle = {stdin: execute(reference, stdin) for stdin in inputs}
    for level in levels:
        sy = work / f"O{level}.sy"
        sy.write_text(program, encoding="utf-8")
        _, exe = runner.compile(sy, f"-O{level}")
        for stdin, expected in oracle.items():
            actual = execute(exe, stdin)
            if expected == actual:
                continue
            lines = zip(seeds, expected.splitlines(), actual.splitlines())
            differing = [seed for seed, ref, got in lines if ref != got]
            raise RuntimeError(
                f"{exe} input {stdin!r}, differing seeds: {differing}\nExpected:\n{expected}\nActual:\n{actual}"
            )


def batch(args: argparse.Namespace, seeds: range) -> bool:
    work = Path(tempfile.mkdtemp(prefix=f"lab4-{seeds.start}-", dir=ROOT / ".temp"))
    runner = Runner(args.compiler, args.clang, args.llvm_as, args.runtime, work)
    try:
        compare(runner, seeds, args.opt)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        opts = " ".join(map(str, args.opt))
        print(f"FAIL --start {seeds.start} --count {len(seeds)} --opt {opts} (artifacts: {work})\n{error}", flush=True)
        return False
    shutil.rmtree(work)
    return True


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    tool_options(parser)
    parser.add_argument("--seed", "--start", type=int, help="first function seed; replays one case when used alone")
    parser.add_argument("--count", type=int, help="number of consecutive functions (default suite: 512)")
    parser.add_argument("--opt", type=int, nargs="+", choices=range(4), default=[1, 2])
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    start = args.seed or 0
    count = args.count if args.count is not None else (1 if args.seed is not None else 512)
    if start < 0 or count < 1 or args.jobs < 1:
        parser.error("Use a nonnegative seed and positive count and jobs")
    (ROOT / ".temp").mkdir(exist_ok=True)
    # Independent functions share a compiler invocation, never mutable state.
    batches = [range(i, min(i + 8, start + count)) for i in range(start, start + count, 8)]
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        passed = sum(pool.map(partial(batch, args), batches))
    if passed != len(batches):
        raise SystemExit(f"{len(batches) - passed}/{len(batches)} differential batches failed")
    print(f"PASS seeds {start}..{start + count - 1}: {count * len(VECTORS) * len(args.opt)} comparisons")


if __name__ == "__main__":
    main()
