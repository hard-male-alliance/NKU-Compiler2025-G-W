"""Compile SysY to native assembly, link with Linux GCC and execute under QEMU."""

from __future__ import annotations

import argparse
import os
import random
import re
import shlex
import shutil
import signal
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from fnmatch import fnmatchcase
from functools import lru_cache
from itertools import zip_longest
from pathlib import Path

from lab4_test import EXAMPLE_RUNS, OPTIMIZATION_EXAMPLE

ROOT = Path(__file__).resolve().parents[1]


@dataclass(frozen=True)
class Witness:
    code: str
    symbols: tuple[str, ...] = ("bridge",)


@dataclass(frozen=True)
class Case:
    name: str
    source: str | Path
    # Each golden includes the process exit code. None denotes a deliberate shape trap.
    runs: tuple[tuple[str, str | None], ...]
    foreign: Witness | None = None
    march: str | None = None
    stack_size: int | None = None


def abi_case(target: str) -> Case:
    """SysY -> GCC -> SysY: check each boundary separately, including stack and register overflow."""
    # The 9th float arrives while all integer registers are free. LP64D uses
    # a0 there, AAPCS64 uses the stack. Then exhaust both banks, alternating
    # classes, and finish with a 64-bit pointer after the scalar arguments.
    types = ["float"] * 10 + ["int", "float"] * 30 + ["int"] * 10
    values = [str(i - 34 if t == "int" else i + 0.25) for i, t in enumerate(types)]
    params = ", ".join(f"{t} a{i}" for i, t in enumerate(types)) + ", int buf[]"
    args = ", ".join(f"a{i}" for i in range(len(types))) + ", buf"
    reads = "\n".join(f"{t} a{i}=get{t}();" for i, t in enumerate(types))
    checks = "\n".join(f"if (a{i} != -({v})) return -{i + 1};" for i, v in enumerate(values))
    source = f"""
        float inspect({params}) {{
            int x = getint();
            {checks}
            return buf[17999] + x * 0.25;
        }}
        float bridge({params}) {{
            if (buf[0]) return bridge({args});
            return -99.0;
        }}
        int main() {{
            int buf[18000] = {{}};
            buf[17999] = getint();
            {reads}
            putint(bridge({args}) * 4);
            return buf[0];
        }}
    """
    # Keep double-precision and full-width integer sentinels in preserved
    # registers across inspect(). Saving only the SysY widths would lose bits.
    if target == "riscv64":
        move, gpr, fpr, constraint = "mv", "s1", "fs0", "f"
    else:
        move, gpr, fpr, constraint = "mov", "x19", "v8", "w"
    pin = f'__asm__ volatile ("" : "+r"(word), "+{constraint}"(real));'
    checks = "\n".join(f"if (a{i} != {v}) return -{i + 101};" for i, v in enumerate(values))
    reverse = ", ".join(f"-a{i}" for i in range(len(types))) + ", buf"
    foreign = f"""
        extern float inspect({params});
        float bridge({params}) {{
            unsigned long sp;
            __asm__ volatile ("{move} %0, sp" : "=r"(sp));
            if (sp % 16 != 0) return -201;
            {checks}
            if (buf[0] != 0 || buf[17999] != 1000) return -202;
            buf[0] = 139;
            buf[17999] += 9;
            register unsigned long word __asm__("{gpr}") = 0x1234567887654321UL;
            register double real __asm__("{fpr}") = 1.234567890123;
            {pin}
            float result = inspect({reverse});
            {pin}
            if (word != 0x1234567887654321UL || real != 1.234567890123) return -203;
            return result;
        }}
    """
    return Case("abi", source, ((" ".join(["1000", *values, "7"]), "4043\n139"),), Witness(foreign))


def abi_values(layout: str, rng: random.Random) -> tuple[str, str, str, str]:
    """Return the two call lists and their independent checks. Failure codes
    -(1+i) and -(10001+i) identify argument i in C and SysY respectively.
    """
    integers = (0, 1, -1, 65535, 65536, -2049, 2048, -2147483647, 2147483647, -65535, 2047, -2048)
    floats = ("-0.0", "0.0", "-1.0", "3.75", "-0x1.fffffep+127", "0x1p-149", "1.9921875", "12.125", "-8192.25")
    caller: list[str] = []
    callee: list[str] = []
    check_c: list[str] = []
    check_sy: list[str] = []
    for i, kind in enumerate(layout):
        if kind == "p":
            row = rng.randrange(16)
            caller.append(f"data[{row}]")
            callee.append(f"a{i}")
            check_c.append(f"if(a{i}[1]!={row * 445 + 24}) return -{i + 1};")
            check_sy.append(f"if(a{i}[1]!={row * 445 + 24}) return -{i + 10001};")
            continue
        for values, checks, base in ((caller, check_c, 1), (callee, check_sy, 10001)):
            literal = str(rng.choice(integers)) if kind == "i" else rng.choice(floats)
            values.append(literal)
            sign = ""
            if literal in ("-0.0", "0.0"):
                sign = f" || (1.0/a{i}<0.0)!={int(literal == '-0.0')}"
            checks.append(f"if(a{i}!=({literal}){sign}) return -{i + base};")
    return ", ".join(caller), ", ".join(callee), "\n".join(check_c), "\n".join(check_sy)


def abi_batch(name: str, layouts: list[str]) -> Case:
    rng = random.Random(9423)
    sy: list[str] = []
    c: list[str] = []
    symbols: list[str] = []
    main = ["int main() { int data[16][2]; for(int i=0;i<16;i=i+1) data[i][1]=i*445+24;"]
    for k, layout in enumerate(layouts):
        ret = rng.choice(["int", "float"])
        args = ", ".join(f"a{i}" for i in range(len(layout)))
        decls = {"i": "int a{}", "f": "float a{}", "p": "int a{}[]"}
        params = ", ".join(decls[t].format(i) for i, t in enumerate(layout))
        caller, callee, check_c, check_sy = abi_values(layout, rng)
        sy.append(f"{ret} probe{k}({params}) {{int x=getint();\n{check_sy}\nreturn x;}}")
        sy.append(f"{ret} bridge{k}({params}) {{if(getint())return bridge{k}({args});return -30000;}}")
        c.append(f"extern {ret} probe{k}({params or 'void'});")
        c.append(f"{ret} bridge{k}({params or 'void'}) {{\n{check_c}\nreturn probe{k}({callee});}}")
        symbols.append(f"bridge{k}")
        main.append(f"putint(bridge{k}({caller})); putch(10);")
    stdin = "".join(f"{k + 21}\n" for k in range(len(layouts)))
    code = "\n".join([*sy, *main, "return 0;}"])
    return Case(name, code, ((stdin, stdin + "0"),), Witness("\n".join(c), tuple(symbols)))


def abi_sweep() -> list[Case]:
    # Sweep both sides of the register/stack boundary, then vary argument
    # order, pointer aliases and spill pressure independently of the compiler.
    rng = random.Random(46399)
    signatures = []
    for ni in range(11):
        for nf in range(11):
            seq = list("i" * ni + "f" * nf)
            signatures.extend(["".join(seq), "".join(reversed(seq))])
            rng.shuffle(seq)
            signatures.append("".join("p" if t == "i" and rng.random() < 0.4 else t for t in seq))
    for n in range(14, 94):
        signatures.append("".join(rng.choices("ifp", weights=[6, 6, 1], k=n)))
    signatures = list(dict.fromkeys(signatures))
    # 2,056 stack arguments exceed even the scaled 12-bit word offset on ARM.
    batches = [abi_batch("abi-wide", ["if" * 1036])]
    batches.extend(abi_batch(f"abi-{i}", signatures[i : i + 30]) for i in range(0, len(signatures), 30))
    return batches


def arithmetic_case() -> Case:
    rng = random.Random(311928)
    sample = {1, 3, 7, 10, 100, 1000, 998244353, 1500000001, 1000000007, 1073741827}
    for k in range(1, 31):
        sample.update((2**k - 1, 2**k, 2**k + 1))
    sample.update(rng.randint(1, 2**31 - 1) for _ in range(96))
    sample.add(2147483647)
    divisors = sorted(sample | {-x for x in sample} | {-2147483648})
    powers = [f"0x1p{k}" for k in range(-149, 128)]
    powers += ["0.0", "3.0", "0x1.fffffep127", "0x1.000002p0", "0x1.fffffep-1"]
    scales = [sign + v for v in powers for sign in ("", "-")]
    sy = ["void divide_int(int x,int out[]) {"]
    sy.extend(f"out[{2 * i}]=x/({d}); out[{2 * i + 1}]=x%({d});" for i, d in enumerate(divisors))
    sy.append("}\nvoid divisible(int x,int out[]) {")
    sy.extend(f"out[{i}]=(x%({-(1 << i)})==0);" for i in range(32))
    sy.append("}\nvoid divide_float(float x,float out[]) {")
    sy.extend(f"out[{i}]=x/({d});" for i, d in enumerate(scales))
    sy += [
        f"out[{len(scales)}]=-x; }}",
        "int bridge(int n) { if(n) return bridge(n-1); return 42; }",
        "int main() { return bridge(1); }",
    ]
    c = f"static const int divisors[] = {{{','.join(map(str, divisors))}}};\n"
    c += f"static const float scales[] = {{{','.join(scales)}}};\n"
    c += Path(__file__).with_name("native_arithmetic.c").read_text(encoding="utf-8")
    return Case("arithmetic", "\n".join(sy), (("", "0"),), Witness(c))


def smoke(target: str) -> list[Case]:
    rotation = """
        int visits;
        int tick(int x) { visits = visits + 1; return x; }
        float recurse(int n, float x) {
            if (!n) return x;
            return recurse(n-1,x+0.25)+x;
        }
        int main() {
            int n=getint(), x=2, y=3, z=5, sum=0;
            float p=1.5, q=-2.25;
            for (int i=0; i<n; i=i+1) {
                int t=x; x=y; y=z; z=t;
                float r=p; p=q; q=r;
                int gate=(i%2 && tick(i)) || (i==4 && tick(i));
                if (gate) sum=sum+x;
                else if (i%3) sum=sum-y;
            }
            putint(x*100+y*10+z); putch(10);
            putint(sum); putch(10);
            putint(recurse(n,p)*8); putch(10);
            putint(q*4);
            return visits;
        }
    """
    fp = """
        float g[5]={1.0,-0.0,0.0,-3.75};
        int main() {
            float x=getfloat(), z=g[getint()];
            putfloat(z); putch(10);
            putint(g[0]/z<0.0); putch(10);
            putint((x==z)+2*(x!=z)+4*(x<z)+8*(x<=z)+16*(x>z)+32*(x>=z)); putch(10);
            if (x<z) putch(76); else if (x>=z) putch(71); else putch(78);
            float y=getfloat();
            putch(10); putint(y);
            return x && g[4]==0.0;
        }
    """
    tensor = """
        tensor int add(tensor int x[], tensor int y[], int a, int b, int c, int d, int e, int f, int g, int h) {
            return x+y+(a+b+c+d+e+f+g+h);
        }
        void repeat(tensor int x[], tensor int y[]) {
            for (int i=0; i<300; i=i+1)
                x=add(x+1,y,2,3,4,5,6,7,8,9);
        }
        int main() {
            tensor int x[4099]={9}, y[4099]={1}, z[2]={};
            y[4098]=-3;
            if (getint()) repeat(x,z); else repeat(x,y);
            putint(x[0]); putch(10); putint(x[4098]);
            tensor float a[2][3]={1.5,-2.0,3.0,4.0}, b[3][1]={4.0,2.0,-1.0};
            tensor float c[2][1]=a@b;
            return c[0][0]+c[1][0];
        }
    """
    aliases = ("riscv", "rv64", "") if target == "riscv64" else ("armv8", "arm64")
    division = """
        int main() {
            int x=getint(), d=getint();
            putint(x/d); putch(10); putint(x%d);
            return (x>=-2048) + (x<2048)*2 + (x==2147483647)*4;
        }
    """
    divisors = (
        ("-2147483648 2049", "-1048064\n-512\n2"),
        ("2147483647 -2048", "-1048575\n2047\n5"),
        ("-87 -13", "6\n-9\n3"),
    )
    return [
        abi_case(target),
        Case("optimization-walkthrough", OPTIMIZATION_EXAMPLE, EXAMPLE_RUNS),
        arithmetic_case(),
        Case(
            "rotation",
            rotation,
            (("0", "235\n0\n12\n-9\n0"), ("5", "523\n10\n-78\n6\n3"), ("8", "523\n17\n180\n-9\n5")),
        ),
        Case(
            "ieee",
            fp,
            (
                ("nan 1 -3.75", "-0x0p+0\n1\n2\nN\n-3\n1"),
                ("-0 2 3.75", "0x0p+0\n0\n41\nG\n3\n0"),
                ("-3 1 -0.75", "-0x0p+0\n1\n14\nL\n0\n1"),
                ("inf 2 0.75", "0x0p+0\n0\n50\nG\n0\n1"),
            ),
        ),
        Case("tensor", tensor, (("0", "13809\n12600\n15"), ("1", None))),
        *[Case(f"alias-{name or 'default'}", division, divisors, march=name) for name in aliases],
    ]


def fixtures(suite: str) -> list[Case]:
    directory = ROOT / "testcase" / suite
    cases = []
    for path in sorted(directory.rglob("*.sy")):
        name = path.relative_to(directory).with_suffix("").as_posix()
        data = path.with_suffix(".in")
        stdin = data.read_bytes().decode() if data.exists() else ""
        expected = path.with_suffix(".out").read_text(encoding="utf-8")
        cases.append(Case(name, path, ((stdin, expected),)))
    if not cases:
        raise RuntimeError(f"No fixtures in {directory}")
    return cases


def stress() -> list[Case]:
    # One loop body exceeds both the RV64 JAL and A64 conditional branch spans.
    n = 36000
    program = "int compute(int x,int y){while(y!=0){\n" + "x=(x*7)%100000007+y;\n" * n
    program += "y=y-1;}return x;}\nint main(){putint(compute(359,getint()));return 19;}"
    runs = []
    for turns in (0, 1, 2):
        x = 359
        for y in range(turns, 0, -1):
            for _ in range(n):
                x = (x * 7) % 100000007 + y
        runs.append((str(turns), f"{x}\n19"))
    cases = [Case("far-branches", program, tuple(runs))]

    # Sparse access tests 64-bit frame sizes and incoming arguments without
    # physically touching the intervening pages of the guest stack.
    for size in (2**29 + 89, 2**30 + 49, 2**31 - 17):
        program = f"""
            int check(int pos,int x,int a,int b,int c,int d,int e,int f,int g,int h){{
                int local[{size}];
                local[0]=x;
                local[{size - 1}]=x+g+h;
                putint(local[pos]);
                return local[0]+local[{size - 1}];
            }}
            int main(){{return check(getint(),12,1,2,3,4,5,6,7,8);}}
        """
        edges = (("0", "12\n39"), (str(size - 1), "27\n39"))
        cases.append(Case(f"frame-{size}", program, edges, stack_size=10 * 1024**3))
    return cases


def build(cmd: list[str], work: Path) -> str:
    proc = subprocess.run(cmd, cwd=work, text=True, capture_output=True, timeout=30, check=False)
    if proc.returncode:
        raise RuntimeError(f"{shlex.join(cmd)} exited {proc.returncode}:\n{proc.stdout}{proc.stderr}")
    return proc.stdout


def execute(runner: str, work: Path, stdin: str, expected: str | None, stack_size: int | None = None) -> None:
    flags = ["-s", str(stack_size)] if stack_size else []
    proc = subprocess.run(
        [runner, *flags, "./program"],
        input=stdin,
        cwd=work,
        text=True,
        errors="backslashreplace",
        capture_output=True,
        timeout=60,
        check=False,
    )
    if expected is None:
        if proc.returncode not in (-signal.SIGILL, -signal.SIGTRAP):
            raise RuntimeError(f"expected a shape trap, got {proc.returncode}: {proc.stderr}")
        return
    if proc.returncode < 0:
        raise RuntimeError(f"signal {-proc.returncode} on {stdin[:100]!r}: {proc.stderr}")
    actual = proc.stdout.splitlines() + [str(proc.returncode)]
    for line, (got, want) in enumerate(zip_longest(actual, expected.splitlines()), 1):
        if got == want:
            continue
        if (
            got is not None
            and want is not None
            and re.sub(r"[ \t]+", " ", got.rstrip()) == re.sub(r"[ \t]+", " ", want.rstrip())
        ):
            continue
        raise RuntimeError(
            f"input {stdin[:100]!r}, line {line}: expected {str(want)[:150]!r}, "
            f"got {str(got)[:150]!r}\n{proc.stderr[:500]}"
        )


@lru_cache(maxsize=32)
def compile_witness(cc: str, target: str, code: str, work_dir: Path) -> bytes:
    # Use the same independently compiled object for every SysY level.
    with tempfile.TemporaryDirectory(dir=work_dir) as tmp:
        work = Path(tmp)
        (work / "bridge.c").write_text(code, encoding="utf-8")
        flags = ["-mcmodel=medany"] if target == "riscv64" else []
        build([cc, "-O2", *flags, "-c", "bridge.c", "-o", "bridge.o"], work)
        return (work / "bridge.o").read_bytes()


@dataclass(frozen=True)
class Tools:
    compiler: Path
    target: str
    cc: str
    runner: str
    runtime: Path
    work_dir: Path

    def compile(self, case: Case, opt: int, work: Path) -> None:
        if isinstance(case.source, str):
            source = work / "program.sy"
            source.write_text(case.source, encoding="utf-8")
        else:
            source = case.source
        cmd = [str(self.compiler), "-S", f"-O{opt}", str(source)]
        if case.march is None:
            build([*cmd, "-march", self.target, "-o", "native.s"], work)
            return
        # Exercise aliases and the default target through the stdout pipeline:
        # the complete stream, including any accidental banner, must assemble.
        if case.march:
            cmd.extend(["-march", case.march])
        (work / "native.s").write_text(build(cmd, work), encoding="utf-8")

    def link(self, case: Case, work: Path) -> None:
        files = ["native.s"]
        if case.foreign:
            # SysY has no extern declarations. Let a strong C definition
            # replace the recursive stub without editing generated assembly.
            weak = ", ".join(case.foreign.symbols)
            (work / "wrapper.s").write_text(f'.include "native.s"\n.weak {weak}\n', encoding="utf-8")
            (work / "bridge.o").write_bytes(compile_witness(self.cc, self.target, case.foreign.code, self.work_dir))
            files = ["wrapper.s", "bridge.o"]
        flags = ["-mcmodel=medany", "-Wl,--no-relax,-Ttext=0x20000"] if self.target == "riscv64" else []
        build([self.cc, "-static", *flags, *files, str(self.runtime), "-o", "program"], work)

    def run(self, case: Case, opt: int) -> bool:
        label = f"{self.target} -O{opt} {case.name}"
        prefix = f"{self.target}-O{opt}-{case.name.replace('/', '-')}-"
        work = Path(tempfile.mkdtemp(prefix=prefix, dir=self.work_dir))
        stdin = ""
        try:
            self.compile(case, opt, work)
            self.link(case, work)
            for stdin, expected in case.runs:
                execute(self.runner, work, stdin, expected, case.stack_size)
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            (work / "input.txt").write_text(stdin, encoding="utf-8")
            if case.foreign:
                (work / "bridge.c").write_text(case.foreign.code, encoding="utf-8")
            print(f"FAIL {label}: {error}\n  artifacts: {work}", flush=True)
            return False
        shutil.rmtree(work)
        return True


def tool(name: str) -> str:
    path = shutil.which(name)
    if not path:
        raise RuntimeError(f"Missing tool: {name}")
    return os.path.abspath(path)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=["riscv64", "aarch64"], default="riscv64")
    parser.add_argument("--compiler", type=Path, default=ROOT / "bin/compiler")
    parser.add_argument("--cc")
    parser.add_argument("--runner")
    parser.add_argument("--runtime", type=Path)
    parser.add_argument("--work-dir", type=Path, default=ROOT / ".temp/lab5")
    parser.add_argument("--opt", type=int, nargs="+", choices=range(4), default=range(4))
    suite = parser.add_mutually_exclusive_group()
    suite.add_argument("--abi-sweep", action="store_true", help="exercise mixed GCC/SysY signatures and wide calls")
    suite.add_argument("--stress", action="store_true", help="long branches and sparse frames (10 GiB virtual stack)")
    suite.add_argument(
        "--functional", dest="suite", action="store_const", const="functional", help="run Basic and Advanced"
    )
    suite.add_argument(
        "--optimize", dest="suite", action="store_const", const="optimize", help="run the optimizer fixtures"
    )
    parser.add_argument("--case", default="*", help="case glob, e.g. abi or Advanced/70_*")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    args = parser.parse_args()
    runtime_dir = Path(os.environ.get("SYSY_RUNTIME_DIR", ROOT / ".cache/build/default/lib"))
    archive = "libsysy_riscv.a" if args.target == "riscv64" else "libsysy_aarch.a"
    tools = Tools(
        args.compiler.resolve(strict=True),
        args.target,
        tool(args.cc or f"{args.target}-linux-gnu-gcc"),
        tool(args.runner or f"qemu-{args.target}"),
        (args.runtime or runtime_dir / archive).resolve(strict=True),
        args.work_dir.resolve(),
    )
    tools.work_dir.mkdir(exist_ok=True, parents=True)
    if args.stress:
        cases = stress()
    elif args.abi_sweep:
        cases = abi_sweep()
    elif args.suite:
        cases = fixtures(args.suite)
    else:
        cases = smoke(args.target)
    chosen = [case for case in cases if fnmatchcase(case.name, args.case)]
    if not chosen or args.jobs < 1:
        parser.error("select at least one case and a positive job count")
    if args.abi_sweep:
        print(f"{sum(len(c.foreign.symbols) for c in chosen if c.foreign)} mixed ABI signatures per level")
    failures = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for opt in args.opt:
            start = time.monotonic()
            passed = sum(pool.map(tools.run, chosen, [opt] * len(chosen)))
            failures += len(chosen) - passed
            print(
                f"{tools.target} -O{opt}: {passed}/{len(chosen)} passed in {time.monotonic() - start:.2f}s", flush=True
            )
    if failures:
        raise SystemExit(f"{failures} native case(s) failed")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc)) from exc
