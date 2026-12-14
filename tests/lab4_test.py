"""Verify the optimizer's own LLVM IR and execute it without host optimizations."""

from __future__ import annotations

import argparse
import os
import re
import shlex
import shutil
import signal
import subprocess
import tempfile
from dataclasses import dataclass, replace
from itertools import zip_longest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "testcase" / "optimize"
RUNTIME_DIR = ROOT / ".cache/build/default/lib"


def tool_options(parser: argparse.ArgumentParser, runtime_dir: Path = RUNTIME_DIR) -> None:
    directory = Path(os.environ.get("SYSY_RUNTIME_DIR", runtime_dir))
    parser.add_argument("--compiler", type=Path, default=ROOT / "bin/compiler")
    parser.add_argument("--runtime", type=Path, default=directory / "libsysy_x86.a")
    parser.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    parser.add_argument("--llvm-as", default=shutil.which("llvm-as"))


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def build(argv: list[str], timeout: int = 30) -> None:
    result = subprocess.run(argv, capture_output=True, text=True, timeout=timeout, check=False)
    if result.returncode:
        raise RuntimeError(f"{shlex.join(argv)} exited {result.returncode}:\n{result.stdout}{result.stderr}")


def execute(exe: Path, stdin: str, expected: str, timeout: int = 1) -> None:
    result = subprocess.run(
        [str(exe)], input=stdin, text=True, capture_output=True, timeout=timeout, cwd=exe.parent, check=False
    )
    require(result.returncode >= 0, f"{exe.name}: signal {-result.returncode} on input {stdin[:100]!r}")

    # The last line of a SysY golden is the exit status, even for empty stdout.
    actual = result.stdout.splitlines() + [str(result.returncode)]
    golden = expected.splitlines()

    def normalized(line: str | None) -> str | None:
        return None if line is None else re.sub(r"[ \t]+", " ", line.rstrip())

    for i, (got, want) in enumerate(zip_longest(actual, golden), 1):
        if got != want and normalized(got) != normalized(want):
            raise RuntimeError(f"{exe.name}: input {stdin[:100]!r}, line {i}: expected {want!r}, got {got!r}")


@dataclass(frozen=True)
class Runner:
    compiler: Path
    clang: str
    assembler: str | None
    runtime: Path
    work: Path
    output: Path | None = None
    timeout: int = 1

    def compile(self, source: Path, opt: str) -> tuple[Path, Path]:
        ir = self.work / (source.stem + ".ll")
        exe = self.work / source.stem
        build([str(self.compiler), "-llvm", opt, str(source), "-o", str(ir)], timeout=10)
        if self.output:
            shutil.copyfile(ir, self.output / ir.name)
        if self.assembler:
            build([self.assembler, str(ir), "-o", os.devnull])
        build([self.clang, "-O0", "-Wno-override-module", str(ir), str(self.runtime), "-o", str(exe)])
        return ir, exe

    def run(self, source: Path, *runs: tuple[str, str], opt: str = "-O1") -> str:
        ir, exe = self.compile(source, opt)
        for stdin, expected in runs:
            execute(exe, stdin, expected, self.timeout)
        return ir.read_text(encoding="utf-8")

    def program(self, name: str, source: str, *runs: tuple[str, str], opt: str = "-O1", inspect: str = "main") -> str:
        path = self.work / f"{name}.sy"
        path.write_text(source, encoding="utf-8")
        ir = self.run(path, *runs, opt=opt)
        pattern = r"^define i32 @" + re.escape(inspect) + r"\([^)]*\)\s*\{(.*?)^\}"
        body = re.search(pattern, ir, flags=re.MULTILINE | re.DOTALL)
        if body is None:
            raise RuntimeError(f"{name}: missing {inspect} definition")
        return body[1]


def fixtures(runner: Runner, directory: Path = FIXTURES, opt: str = "-O1") -> None:
    sources = sorted(directory.rglob("*.sy"))
    require(bool(sources), f"No SysY programs under {directory}")
    passed = 0
    for source in sources:
        name = source.relative_to(ROOT / "testcase")
        try:
            data = source.with_suffix(".in")
            stdin = data.read_bytes().decode("utf-8") if data.exists() else ""
            ir = runner.run(source, (stdin, source.with_suffix(".out").read_text(encoding="utf-8")), opt=opt)
            if source.parent.name in ("basic_mem2reg", "mem2reg"):
                require("alloca" not in ir, "scalar allocation survived promotion")
            if source.parent.name == "eliUnreachablebb":
                require(len(ir.encode()) <= 8000, "IR exceeds the 8000-byte classroom limit")
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            print(f"FAIL {name}: {error}", flush=True)
            continue
        print(f"PASS {name}", flush=True)
        passed += 1
    print(f"{directory.name} {opt}: {passed}/{len(sources)} passed")
    require(passed == len(sources), f"{directory.name} fixture failures")


def loop_code(body: str) -> str:
    """Find blocks with a nonempty path back to themselves, independent of printing order."""
    parts = re.split(r"^(\w+):", body, flags=re.MULTILINE)
    blocks = dict(zip(parts[1::2], parts[2::2]))
    edges = {name: re.findall(r"label %(\w+)", code) for name, code in blocks.items()}
    cyclic = []
    for name, code in blocks.items():
        work = [name]
        seen: set[str] = set()
        while work:
            node = work.pop()
            if node in seen:
                continue
            seen.add(node)
            if name in edges[node]:
                cyclic.append(code)
                break
            work.extend(edges[node])
    return "".join(cyclic)


def promotion(runner: Runner) -> None:
    loop = """
        int checks = 0;
        int tick(int x) { checks=checks+1; return x; }
        int main() {
            int n=getint(), i=0, sum=0; float f=0.25;
            while (i<n) {
                i=i+1;
                if (i%2==0) continue;
                if (i>7) break;
                int gate=(i<3 && tick(i)) || (i==5 && tick(i));
                sum=sum+i+gate;
                if (gate) f=f+0.5; else f=f+1.5;
            }
            putint(sum); putch(10); putint(f*4);
            return checks;
        }
    """
    examples = (("-1", "0\n1\n0"), ("12", "18\n17\n2"))
    raw = runner.program("baseline", loop, *examples, opt="-O0")
    require("alloca" in raw, "-O0 should retain local storage")
    promoted = runner.program("promotion", loop, *examples, opt="-O")
    require(
        "alloca" not in promoted and "phi i32" in promoted and "phi float" in promoted,
        "promotion: expected SSA for both integer and floating loop variables",
    )


def propagation(runner: Runner) -> None:
    copied = runner.program(
        "tensor copy",
        """
        int main() {
            tensor int a[4100]={4,8}, b[4100];
            a[4096]=38;
            b=a;
            a[0]=9; a[4096]=1;
            b[1]=0;
            return b[0]+b[65]+b[4095]+b[4096]+a[1];
        }
        """,
        ("", "50"),
    )
    require("ret i32 50" in copied, "SCCP: tensor copies must preserve independent values and implicit zeroes")

    folded = runner.program(
        "memory join",
        """
        int main() {
            int a[2];
            if (getint()) { a[0]=23; a[1]=7; } else { a[0]=19; a[1]=7; }
            int i=getint();
            putint(a[1]+35); putch(10);
            a[i]=39;
            return a[0];
        }
        """,
        ("0 1", "42\n19"),
        ("1 1", "42\n23"),
        ("1 0", "42\n39"),
    )
    require("@putint(i32 42)" in folded, "SCCP: equal array elements at a join must fold across getint")

    # A conditional call invalidates the array, then only its first element
    # is rewritten. Memory facts must converge around both loop backedges.
    runner.program(
        "nested memory",
        """
        int touch(int a[]) { a[1]=a[1]+5; return 1; }
        int main() {
            int n=getint(), i=0;
            int a[2]={1,2};
            while (i<n) {
                i=i+1;
                if (n<3 || (n && touch(a))) {}
                a[0]=i;
                for (int j=0; j<n; j=j+1) {
                    if (j%2) continue;
                    a[0]=a[0]+1;
                }
            }
            return a[0]+a[1];
        }
        """,
        ("0", "3"),
        ("2", "5"),
        ("5", "35"),
    )

    runner.program(
        "alias",
        """
        int total;
        void touch(int a[], int b[], int i) { a[0]=10; b[i]=37; total=total+a[0]; }
        int main() {
            int a[2]={7,8}, n=getint(), before=a[0];
            total=5;
            touch(a,a,n);
            putint(a[0]+a[1]);
            return before+total;
        }
        """,
        ("0", "45\n49"),
        ("1", "47\n22"),
    )

    folded = runner.program(
        "constant paths",
        """
        int main() {
            int a=19, b=23; float x=1.0, y=-0.0;
            if (a+b!=42) putint(getint());
            if (x/y<0.0) return 139;
            return 0;
        }
        """,
        ("", "139"),
    )
    require("@getint(" not in folded, "SCCP: unreachable call survived")

    self_comparison = runner.program(
        "integer and IEEE equality",
        """
        int main() {
            int n=getint();
            if (n!=n) putint(99);
            float x=n;
            x=x/x;
            if (x!=x) return 7;
            return 2;
        }
        """,
        ("0", "7"),
        ("5", "2"),
    )
    require("@putint(" not in self_comparison, "SCCP: an integer is equal to itself")


def aliases(runner: Runner) -> None:
    formal = runner.program(
        "formal alias",
        """
        int probe(int a[], int b[], int i) {
            a[0]=42;
            int k=a[0];
            b[i]=37;
            return k+a[0];
        }
        int main() {
            int a[2], b[2], i=getint();
            putint(probe(a,a,i));
            return probe(a,b,i);
        }
        """,
        ("0", "79\n84"),
        ("1", "84\n84"),
        inspect="probe",
    )
    require(formal.count("load i32") == 1, "SCCP: only the load before the possibly aliased store can fold")

    both = runner.program(
        "global alias",
        """
        int g[2];
        int probe(int a[], int i) {
            g[0]=42;
            int x=g[0];
            a[i]=37;
            x=x+g[0];
            a[0]=42;
            int y=a[0];
            g[i]=37;
            return x+y+a[0];
        }
        int main() {
            int a[2], i=getint();
            putint(probe(g,i));
            return probe(a,i);
        }
        """,
        ("0", "158\n168"),
        ("1", "168\n168"),
        inspect="probe",
    )
    require(both.count("load i32") == 2, "SCCP: a formal and a global can clobber one another in either direction")


def scalar(runner: Runner) -> None:
    combined = runner.program(
        "integer coefficients",
        """
        int main() {
            int x=getint(), y=getint(), t=x+y;
            int a=(t+t+t+t+t+t+t)*4-2*t+10;
            putint(a);
            if (3*x-(x+x+x)) putch(99);
            return t;
        }
        """,
        ("6 9", "400\n15"),
        ("-9 2", "-172\n249"),
        ("2147483647 0", "-16\n255"),
        opt="-O3",
    )
    require(combined.count("add i32") <= 2 and "@putch(" not in combined, "integer reassociation and late SCCP")

    common = runner.program(
        "dominance",
        """
        int main() {
            int a=getint(), b=getint(), v=a*b;
            if (a<0) putint(b*a+(a-b)); else putint(a*b+(b-a));
            return v+124;
        }
        """,
        ("-2 5", "-17\n114"),
        ("0 3", "3\n124"),
    )
    require(common.count("mul i32") == 1, "CSE: a dominating product should be reused in both arms")

    moved = runner.program(
        "division",
        """
        int main() {
            int n=getint(), d=getint(), e=getint(), sum=0;
            for (int i=0; i<n; i=i+1) {
                sum=sum+(100/d+2);
                if (e!=0) sum=sum+30/e;
            }
            return sum;
        }
        """,
        ("0 0 0", "0"),
        ("3 4 0", "81"),
        ("2 5 3", "64"),
    )
    require(
        "sdiv i32 100," in moved and "sdiv i32 100," not in loop_code(moved),
        "LICM: the unconditional division should execute outside the cycle",
    )

    runner.program(
        "loop effects",
        """
        int visits=0;
        int test(int x) { visits=visits+1; return x>0; }
        int main() {
            int n=getint(), d=getint(), s=0;
            while (test(n)) { s=s+30/d; n=n-1; }
            return visits+s;
        }
        """,
        ("0 0", "1"),
        ("3 5", "22"),
    )


def elimination(runner: Runner) -> None:
    dead = runner.program(
        "dead loop",
        """
        int main() {
            int n=getint(), k=0, s=1;
            while (k<n) { if (k%2) s=s*17; k=k+1; }
            if (n<0) s=n*33;
            int unused[3]={n+77,s};
            if ((n-n)+getint()*0) putint(99);
            return getint();
        }
        """,
        ("8 12 9", "9"),
    )
    require(
        all(op not in dead for op in ("br i1", "add i32", "mul i32", "alloca")),
        "ADCE: dead control flow, arithmetic or local writes survived",
    )
    require(
        dead.count("call i32 @getint()") == 3 and "@putint(" not in dead,
        "integer identities must fold the branch while retaining all input effects",
    )

    diverges = runner.program(
        "nonreturning path",
        """
        int spin(int x) { while (1) { putint(x); x=x+1; } }
        int main() { if (getint()) while (1) {} return 7; }
        """,
        ("0", "7"),
    )
    require("br i1" in diverges and bool(loop_code(diverges)), "ADCE: lost a non-returning branch")

    counted = runner.program(
        "counter directions",
        """
        int main() {
            int n=getint(), i=0;
            while (n>i) i=1+i;
            i=n;
            while (0<i) i=i-1;
            i=0;
            while (1) { if (i>=n) break; i=i+1; }
            if (n>0) {
                i=0;
                while (i<n) i=i+1;
                return 42;
            }
            return n;
        }
        """,
        ("12", "42"),
        ("-1", "255"),
    )
    require(not loop_code(counted), "ADCE: finite loops with reversed comparisons or exits survived")


def inlining(runner: Runner) -> None:
    inlined = runner.program(
        "inline",
        """
        int sub(int a, int b) { return a-b; }
        int rev(int x, int y) { return sub(y,x); }
        void adjust(int a[], int n) { if (n<0) return; a[0]=a[0]+rev(n,8); }
        int choose(int x) { if (x<0) return 7-x; return x+6; }
        int main() {
            int n=getint(), v=choose(n);
            int a[1]={v};
            if (n) v=v+choose(-n);
            adjust(a,n);
            return v+a[0];
        }
        """,
        ("-3", "29"),
        ("0", "20"),
        ("4", "35"),
        opt="-O2",
    )
    require("@choose(" not in inlined and "@adjust(" not in inlined, "inline: small multi-return calls survived")

    runner.program(
        "dynamic tensor",
        """
        tensor int inc(tensor int a[], int k) { return a+k; }
        void touch(tensor int a[], int k) { a=inc(a,k); }
        int main() {
            int n=getint();
            tensor int a[3]={1,2,3};
            for (int i=0; i<n; i=i+1) touch(a,i);
            return a[0]+a[2];
        }
        """,
        ("0", "4"),
        ("5", "24"),
        opt="-O3",
    )


def tensor_guards(runner: Runner) -> None:
    source = runner.work / "dynamic shape.sy"
    source.write_text(
        """
        int add(tensor int a[], tensor int b[]) { a=a+b; return a[0]; }
        int main() {
            tensor int v[2]={1,2}, w[3]={3,4,5};
            if (getint()) return add(v,w);
            return add(v,v);
        }
        """,
        encoding="utf-8",
    )
    _, exe = runner.compile(source, "-O2")
    execute(exe, "0", "2")
    bad = subprocess.run([str(exe)], input="1", text=True, capture_output=True, timeout=2, cwd=exe.parent, check=False)
    require(bad.returncode in (-signal.SIGILL, -signal.SIGTRAP), "ADCE: lost a live runtime shape check")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    tool_options(parser, RUNTIME_DIR if RUNTIME_DIR.is_dir() else ROOT / "lib")
    suite = parser.add_mutually_exclusive_group()
    suite.add_argument("--suite", choices=["fixtures", "properties"], default="fixtures")
    suite.add_argument("--functional", type=int, choices=range(4), help="run Basic and Advanced at this level")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "test_output")
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    (ROOT / ".temp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="lab4-", dir=ROOT / ".temp") as tmp:
        runner = Runner(args.compiler, args.clang, args.llvm_as, args.runtime, Path(tmp), args.output_dir)
        if args.functional is not None:
            opt = f"-O{args.functional}"
            for group in ("Basic", "Advanced"):
                output = args.output_dir / opt[1:] / group
                output.mkdir(parents=True, exist_ok=True)
                fixtures(replace(runner, output=output, timeout=60), ROOT / "testcase" / "functional" / group, opt)
        elif args.suite == "fixtures":
            fixtures(runner)
        else:
            for check in (promotion, propagation, aliases, scalar, elimination, inlining, tensor_guards):
                check(runner)
                print(f"PASS {check.__name__}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc)) from exc
