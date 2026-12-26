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

# Lab4 的例子可以从两个方向读。先看 walkthrough：它用 examples/optimization.sy 核对
# doc/lab4-reading.md 后半段的四个现象。再用下面的函数名找只改变一个条件的对照程序：
#   promotion → 合流（φ）在哪出现？   elimination → 哪些指令能划掉？
#   scalar → 哪些算式可以复用？        strength_reduction → 步长和入口改变时怎么算？
#   invariant_motion、memory_dependencies → 一次读取能提到哪里？哪次写入会干扰它？
# runner.program 内的多行字符串就是待编译的 SysY，后面的每对字符串是一次运行的输入和预期结果。
ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "testcase" / "optimize"
RUNTIME_DIR = ROOT / ".cache/build/default/lib"
OPTIMIZATION_EXAMPLE: Path = ROOT / "examples/optimization.sy"
EXAMPLE_RUNS: tuple[tuple[str, str], ...] = (("9 1", "30\n108\n145\n93\n0"), ("0 100000000", "30\n0\n0\n0\n0"))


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
    # 例如 EXAMPLE_RUNS 中 30、108、145、93 是四次 putint 的输出，最后的 0 来自 main 的 return。
    # 若例子只有 return 22;，预期结果只写 "22"，它表示退出状态，终端上没有打印数字。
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
        # 这里用两次编译器。先用项目的 compiler 按指定级别 opt 生成 .ll，再让 Clang 以 -O0
        # 链接运行库，得到能在本机运行的文件。下面核对指令形状时读的是第一步产生的 .ll。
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
        return function_body(ir, inspect)


def function_body(module: str, function: str) -> str:
    pattern: str = r"^define \w+ @" + re.escape(function) + r"\([^)]*\)\s*\{(.*?)^\}"
    body: re.Match[str] | None = re.search(pattern, module, flags=re.MULTILINE | re.DOTALL)
    if body is None:
        raise RuntimeError(f"missing {function} definition")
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
            # Keep the one-second classroom budget for the selected optimizations.
            # The separate aggressive-DCE benchmark still executes its billion-trip
            # loop under use-count deletion (about three seconds at Clang -O0).
            execution: Runner = replace(runner, timeout=15) if source.parent.name == "adce" else runner
            ir = execution.run(source, (stdin, source.with_suffix(".out").read_text(encoding="utf-8")), opt=opt)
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
    # 把每个标签和下一个标签之间的文字看作一块，只取 "label %..." 后的跳转目标作边。
    # 从某个块出发至少走一步还能回到自己，它就在环上。例如 stableMemory 的 Block6
    # 虽然印在循环之后，但沿 6 → 7 → 2 进入循环后，回边只去 2，故 6 属于循环外。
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


def walkthrough(runner: Runner) -> None:
    """Keep the live defense example in sync with the transformations it explains."""
    # 先看两份程序对相同输入能否交出相同答案，再看优化具体改了哪里。只看 108 会漏掉
    # “仍在每一轮做乘法”的情况；只找 +14 又看不出循环多跑了一轮。两个问题都值得问。
    original: str = runner.run(OPTIMIZATION_EXAMPLE, *EXAMPLE_RUNS, opt="-O0")
    optimized: str = runner.run(OPTIMIZATION_EXAMPLE, *EXAMPLE_RUNS, opt="-O1")
    require(function_body(original, "sharedProduct").count("mul i32") == 3, "expected three source products")
    require(function_body(optimized, "sharedProduct").count("mul i32") == 1, "one product should feed both arms")
    progression: str = loop_code(function_body(optimized, "progression"))
    require(
        "mul i32" not in progression and "[ 22," in progression and ", 14\n" in progression,
        "expected seed 22 and difference 14 in the recurrence",
    )
    stable: str = function_body(optimized, "stableMemory")
    changing: str = function_body(optimized, "changingMemory")
    for operation in ("@twiceAt(", "load i32", "store i32"):
        require(operation in stable and operation not in loop_code(stable), f"stableMemory: move {operation}")
        require(operation in loop_code(changing), f"changingMemory: each iteration needs {operation}")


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


def values_and_effects(runner: Runner) -> None:
    runner.program(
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

    runner.program(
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

    # A conditional call invalidates the array, then only its first element
    # is rewritten. The following nested loops observe both changes.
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

    runner.program(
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

    runner.program(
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


def aliases(runner: Runner) -> None:
    # probe(a,a,0) 里 b[0] 和 a[0] 是同一格，所以 k + a[0] 是 42 + 37。
    # 换成 probe(a,b,0)，写 b[0] 之后读 a[0] 仍是 42，结果是 84。两个参数名本身说明不了这一点。
    runner.program(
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

    runner.program(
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


def scalar(runner: Runner) -> None:
    runner.program(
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

    siblings: str = runner.program(
        "sibling products",
        """
        int main() {
            int left=getint(), right=getint();
            if (left<0) return left*right+left;
            else return right*left-right;
        }
        """,
        ("-2 5", "244"),
        ("4 5", "15"),
    )
    require(siblings.count("mul i32") == 2, "a sibling branch does not dominate its counterpart")

    floating: str = runner.program(
        "floating expressions",
        """
        int main() {
            float left=getfloat(), right=getfloat();
            putint((left-right)+(left-right));
            return (left<right)+(left<right)+(left>right);
        }
        """,
        ("1.5 3", "-3\n2"),
        ("3 1.5", "3\n1"),
        ("2 2", "0\n0"),
    )
    require(floating.count("fsub float") == 1, "duplicate floating subtraction")
    require(floating.count("fcmp ") == 2, "comparisons must distinguish the predicates")

    runner.program(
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


def strength_reduction(runner: Runner) -> None:
    # Inspect the cycle, not the entire function: a runtime coefficient and
    # step legitimately require a multiplication before the first iteration.
    ascending: str = runner.program(
        "nonzero start",
        """
        int main() {
            int limit=getint(), sum=0;
            for (int index=3; index<limit; index=index+2) sum=sum+(7*index+1);
            return sum;
        }
        """,
        ("3", "0"),
        ("4", "22"),
        ("9", "108"),
    )
    descending: str = runner.program(
        "decreasing induction",
        """
        int main() {
            int step=getint(), scale=getint(), sum=0;
            for (int index=7; index>0; index=index-(step+1)) sum=sum+(index-1)*(scale+1);
            putint(sum);
            return 0;
        }
        """,
        ("1 2", "36\n0"),
        ("2 -3", "-18\n0"),
        ("1 2147483646", "-12\n0"),
    )
    # 先读两条回边，再读两种步长先汇合的情况。输入 7 时 index 依次取 0、1、3、4、6，
    # 每轮累加 5 * index，得到 70。continue 经自己的回边带回 +1，另一条回边带回 +2。
    paths: str = runner.program(
        "two backedges",
        """
        int main() {
            int index=0, limit=getint(), sum=0;
            while (index<limit) {
                sum=sum+index*5;
                if (index%3==0) { index=index+1; continue; }
                index=index+2;
            }
            return sum;
        }
        """,
        ("0", "0"),
        ("7", "70"),
    )
    merged: str = runner.program(
        "merged steps",
        """
        int main() {
            int limit=getint(), stride=getint(), index=0, sum=0;
            while (index<limit) {
                sum=sum+index*7;
                if (index%3==0) index=index+stride+1;
                else index=index+1;
            }
            return sum;
        }
        """,
        ("0 1", "0"),
        ("9 1", "168"),
        ("9 2", "63"),
    )
    nested: str = runner.program(
        "nested subscript",
        """
        int main() {
            int values[8]={1,2,3,4,5,6,7,8}, sum=0, count=getint();
            for (int row=0; row<count; row=row+1)
                for (int column=0; column<3; column=column+1)
                    sum=sum+values[2*column+row];
            return sum;
        }
        """,
        ("0", "0"),
        ("3", "36"),
    )
    for name, body in (
        ("ascending", ascending),
        ("descending", descending),
        ("paths", paths),
        ("merged", merged),
        ("nested", nested),
    ):
        cycle: str = loop_code(body)
        require(bool(cycle) and "mul i32" not in cycle, f"{name}: expected an additive recurrence in the loop")

    runner.program(
        "nonlinear induction",
        """
        int main() {
            int count=getint(), sum=0, index=1;
            for (int round=0; round<count; round=round+1) {
                sum=sum+index*index+round*index;
                index=index*2;
            }
            return sum;
        }
        """,
        ("0", "0"),
        ("4", "119"),
    )


def invariant_motion(runner: Runner) -> None:
    reads: str = runner.program(
        "stable reads and calls",
        """
        int bonus=2;
        int first(int values[]) { return values[0]; }
        int square(int value) { return value*value; }
        int compute(int source[], int count, int seed) {
            int output[4]={}, sum=0;
            for (int index=0; index<count; index=index+1) {
                sum=sum+source[1]+first(source)+square(seed)+bonus;
                output[index]=sum;
            }
            return output[0]+sum;
        }
        int main() {
            int data[2]={4,7};
            return compute(data,getint(),3);
        }
        """,
        ("0", "0"),
        ("3", "88"),
        inspect="compute",
    )
    cycle: str = loop_code(reads)
    require("store i32" in cycle, "the loop must still write the variable subscript")
    for operation in ("load i32", "@first(", "@square(", "@bonus"):
        require(operation in reads and operation not in cycle, f"expected {operation} outside the cycle")

    write: str = runner.program(
        "guarded store",
        """
        int message=12;
        int main() {
            int limit=getint(), value=getint();
            for (int index=0; index<limit; index=index+1) message=value;
            return message;
        }
        """,
        ("0 37", "12"),
        ("4 37", "37"),
    )
    require("store i32" in write and "store i32" not in loop_code(write), "expected a guarded invariant store")

    join: str = runner.program(
        "mandatory join",
        """
        int at(int values[], int position) { return values[position]; }
        int compute(int source[], int count, int position) {
            int saved[5]={}, sum=0;
            for (int index=0; index<count; index=index+1) {
                if (index<3) sum=sum+2; else sum=sum+1;
                saved[index]=sum;
                sum=sum+source[position]+at(source,position);
            }
            return sum+saved[0];
        }
        int main() {
            int source[2]={11,7};
            return compute(source,getint(),getint());
        }
        """,
        ("0 100000000", "0"),
        ("5 1", "80"),
        inspect="compute",
    )
    require("load i32" not in loop_code(join) and "@at(" not in loop_code(join), "mandatory join after disjoint store")

    skipped: str = runner.program(
        "early exit before access",
        """
        int quotient(int divisor) { return 36/divisor; }
        int main() {
            int count=getint(), divisor=getint(), sum=0;
            for (int index=0; index<count; index=index+1) {
                if (divisor==0) break;
                sum=sum+quotient(divisor);
            }
            return sum;
        }
        """,
        ("3 0", "0"),
        ("2 3", "24"),
    )
    require("@quotient(" in loop_code(skipped), "a break may bypass the call entirely")

    # Distinct formal names may denote the same address. A call through a
    # second function can write a global that looks constant inside the loop.
    changing: str = runner.program(
        "aliased reads and transitive effects",
        """
        int counter=1;
        int update() { counter=counter+1; return counter; }
        int forward() { return update(); }
        int read(int values[]) { return values[0]; }
        int compute(int source[], int target[], int count) {
            int sum=0;
            for (int index=0; index<count; index=index+1) {
                sum=sum+source[0]+read(source)+counter;
                sum=sum+forward();
                target[0]=index;
            }
            return sum;
        }
        int main() {
            int data[1]={5}, other[1]={0}, alias=getint();
            if (alias) return compute(data,data,3);
            return compute(data,other,3);
        }
        """,
        ("0", "45"),
        ("1", "27"),
        inspect="compute",
    )
    changing_cycle: str = loop_code(changing)
    require(changing_cycle.count("load i32") >= 2, "a store and indirect write can change both reads")
    require("@read(" in changing_cycle and "@forward(" in changing_cycle, "both calls depend on loop effects")

    runner.program(
        "global aliases formal argument",
        """
        int data[1]={4};
        int current() { return data[0]; }
        int compute(int target[]) {
            int sum=0;
            for (int index=0; index<3; index=index+1) {
                sum=sum+current()+data[0];
                target[0]=index;
            }
            return sum;
        }
        int main() { return compute(data); }
        """,
        ("", "10"),
    )

    runner.program(
        "conditional memory and division",
        """
        int quotient(int divisor) { return 36/divisor; }
        int main() {
            int values[2]={4,7}, count=getint(), divisor=getint(), position=getint(), sum=0;
            for (int index=0; index<count; index=index+1) {
                sum=sum+quotient(divisor);
                if (position==1) sum=sum+values[position];
            }
            return sum;
        }
        """,
        ("0 0 1", "0"),
        ("2 3 100000000", "24"),
        ("2 3 1", "38"),
    )


def cooperating_loop_passes(runner: Runner) -> None:
    # Three fixed indices of one object play distinct roles. Moving the read
    # exposes a stable factor for strength reduction. The assignment to [1]
    # must occur only when the original loop executes at least once.
    # 结合 doc/lab4-reading.md 最后一组循环推演：输入 7 5，index 取 1、3、5。
    # 外提得到固定的 factor = 5，乘积可从 5 开始每次加 10。三轮加 (4+5)、(4+15)、(4+25)，
    # 打印 57，返回改写后的 limits[1] 即 6。输入 1 5 连第一轮都跳过，limits[1] 则保留 11。
    stable: str = runner.program(
        "guarded recurrence",
        """
        int read(int table[]) { return table[0]; }
        int main() {
            int limits[3]={getint(),11,4}, input[1]={getint()}, sum=0;
            for (int index=1; index<limits[0]; index=index+2) {
                int factor=read(input);
                limits[1]=factor+1;
                sum=sum+limits[2]+index*factor;
            }
            putint(sum);
            return limits[1];
        }
        """,
        ("1 5", "0\n11"),
        ("2 5", "9\n6"),
        ("7 5", "57\n6"),
        ("7 -2", "-6\n255"),
        opt="-O3",
    )
    cycle: str = loop_code(stable)
    require("phi i32" in cycle and "@read(" in stable, "expected the loop and the call producing its factor")
    for operation in ("@read(", "mul i32", "load i32", "store i32"):
        require(operation not in cycle, f"guarded recurrence: {operation} still executes per iteration")

    # A variable subscript can change the very next loop test. In particular,
    # the loop must stop after the first iteration when position is zero.
    changing: str = runner.program(
        "mutable bound",
        """
        int read(int table[]) { return table[0]; }
        int main() {
            int limits[2]={4,7}, position=getint(), sum=0;
            for (int index=0; index<limits[0]; index=index+1) {
                sum=sum+read(limits);
                limits[position]=1;
            }
            return sum;
        }
        """,
        ("0", "4"),
        ("1", "16"),
        opt="-O2",
    )
    changing_cycle: str = loop_code(changing)
    for operation in ("@read(", "load i32", "store i32"):
        require(operation in changing_cycle, f"mutable bound: {operation} depends on the variable subscript")


def memory_dependencies(runner: Runner) -> None:
    # A row address is an offset inside the caller's matrix. The same read
    # through two functions may or may not touch the cell being overwritten.
    # 顺着两层调用读到的是 table[1][0]。第一段循环读 4、4、4，第二段读 4、0、1。
    # 六个数相加得 17。两次调用中，前一次能挪到循环外，后一次要观察上一轮的写入。
    matrix: str = runner.program(
        "two dimensional alias",
        """
        int first(int row[]) { return row[0]; }
        int secondRow(int table[][3]) { return first(table[1]); }
        int main() {
            int table[2][3]={{1,2,3},{4,5,6}}, sum=0;
            for (int index=0; index<3; index=index+1) {
                sum=sum+secondRow(table);
                table[0][0]=index;
            }
            for (int index=0; index<3; index=index+1) {
                sum=sum+secondRow(table);
                table[1][0]=index;
            }
            return sum;
        }
        """,
        ("", "17"),
    )
    require(
        matrix.count("@secondRow(") == 2 and loop_code(matrix).count("@secondRow(") == 1,
        "only the write to the observed row must keep its call inside the loop",
    )

    guarded: str = runner.program(
        "guarded dependencies",
        """
        float at(float values[], int position) { return values[position]; }
        float evaluate(float values[], int indices[], int count, int divisor, int position) {
            float sum=0.0, saved[1]={3.0};
            for (int index=0; index<count; index=index+1) {
                int selected=indices[position];
                float current=at(values,selected+1/divisor);
                saved[0]=current;
                sum=sum+values[selected]+current;
            }
            return sum+saved[0];
        }
        int main() {
            float values[3]={5.0,2.0,3.0};
            int indices[2]={1,2}, count=getint(), divisor=getint(), position=getint();
            return evaluate(values,indices,count,divisor,position);
        }
        """,
        ("0 0 100000000", "3"),
        ("2 1 0", "13"),
        ("3 2 1", "21"),
        inspect="evaluate",
    )
    for operation in ("load i32", "sdiv i32", "load float", "call float @at(", "store float"):
        require(
            operation in guarded and operation not in loop_code(guarded),
            f"expected {operation} and its inputs to move together",
        )

    # 每次递归把实参数组交换一次，偶数层时改 right，奇数层时改 left。跟踪一次调用还不够，
    # 要把两个位置都记进 change 的读写摘要。可对照 memory_effects.cpp 中的 pending 循环。
    recursive: str = runner.program(
        "recursive effects",
        """
        void change(int left[], int right[], int depth) {
            if (depth==0) right[0]=right[0]+1;
            else change(right,left,depth-1);
        }
        int main() {
            int left[1]={5}, right[1]={7}, depth=getint(), sum=0;
            for (int index=0; index<3; index=index+1) {
                sum=sum+left[0]*2+right[0];
                change(left,right,depth);
            }
            return sum;
        }
        """,
        ("0", "54"),
        ("1", "57"),
        ("2", "54"),
    )
    require(loop_code(recursive).count("load i32") == 2, "recursive argument swaps may modify either array")


def elimination(runner: Runner) -> None:
    unused: str = runner.program(
        "unused definitions",
        """
        int main() {
            int value=getint();
            int unused=(value+17)*value;
            getint();
            return value;
            putint(66);
        }
        """,
        ("27 9", "27"),
    )
    require("mul i32" not in unused and "add i32" not in unused, "unused chain still has arithmetic")
    require("@putint" not in unused and unused.count("@getint") == 2, "reachability and unused call results")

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
    require(dead.count("call i32 @getint()") == 3, "unused call results must keep the input effects")

    diverges = runner.program(
        "nonreturning path",
        """
        int spin(int x) { while (1) { putint(x); x=x+1; } }
        int main() { if (getint()) while (1) {} return 7; }
        """,
        ("0", "7"),
    )
    require("br i1" in diverges and bool(loop_code(diverges)), "lost a non-returning branch")

    runner.program(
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


def calls(runner: Runner) -> None:
    runner.program(
        "multi-return calls",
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
    require(bad.returncode in (-signal.SIGILL, -signal.SIGTRAP), "lost a live runtime shape check")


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
            for check in (
                walkthrough,
                promotion,
                elimination,
                scalar,
                strength_reduction,
                invariant_motion,
                cooperating_loop_passes,
                memory_dependencies,
                values_and_effects,
                aliases,
                calls,
                tensor_guards,
            ):
                check(runner)
                print(f"PASS {check.__name__}", flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc)) from exc
