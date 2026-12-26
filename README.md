# NKU-Compilers2025

## 注意事项（学术诚信问题）

在基于本框架完成实验时，可以参考开源仓库中的代码，但必须在注释中明确注明自己哪部分代码是参考的其他仓库，并给出自己参考仓库的具体链接，文件以及哪一行代码。如果参考了公开源代码，但是没有在注释中明确注明，将按抄袭处理，当此作业记0分，下面是一个注释的例子。

```cpp
// Reference: https://github.com/llvm/llvm-project/blob/main/llvm/lib/Transforms/Scalar/LICM.cpp line1-line37
```

## 禁止事项

下面列举了一些禁止事项，一旦发现有这些行为，当次实验按0分处理

1. 篡改测试样例来通过测试

2. 特判文件名，函数名，变量名等方式直接根据文件名生成对应的目标代码

3. 特判测试样例输入和输出来通过测试

4. 对一整个函数进行规模较大的模式匹配后直接生成优化后的ir或目标代码(如当函数有11个基本块，且第一个基本块指令数为5条......时使用某种优化)

5. 其他试图获取不公平优势的行为

如果你不清楚什么级别的模式匹配是合法的，下面有一些例子。

合理的模式匹配:

1. 模式匹配数组循环赋值，替换为memset

2. 模式匹配popcount等位运算操作，直接换为汇编指令或者库函数

禁止的模式匹配:

1. 通过判断一个函数有多少个参数，返回值，有多少个基本块，每个基本块从头到尾有什么指令的方式来模式匹配某一个函数，再将该函数替换为人工优化好的算法

## 运行测试

### 1.编译

构建系统使用 CMake 3.25+ 和 Ninja，默认启用 **C++23**，已在 WSL Ubuntu
24.04 的 GCC 13 / Clang 18 上验证。请在 WSL 终端（或 VS Code 的 WSL
远程窗口）中执行以下命令，不要混用 Windows 和 Linux 工具链。

```bash
# 首次安装依赖：包含 Flex/Bison、LLVM、调试器、两种 Linux 交叉工具链和 QEMU。
sudo sh scripts/setup-wsl.sh

# 推荐流程：配置、构建、构建集成冒烟测试。
cmake --preset default
cmake --build --preset default
ctest --preset default

# 使用新构建的编译器；所有生成文件都留在构建目录中。
./.cache/build/default/bin/compiler -lexer -o .cache/tokens.txt testcase/lexer/simple.sy
```

预设构建目录为 `.cache/build/<preset>/`，其中包含 `bin/compiler`、生成的
解析器、运行库及 `compile_commands.json`。源目录不会生成 `yacc.cpp` 等文件；
增量构建和并行构建由 CMake/Ninja 管理，不会自动格式化生成代码。

| 预设 | 用途 |
| --- | --- |
| `default` | 默认 C++23，优化并保留调试信息 |
| `debug` | C++23，无优化调试配置 |
| `clang` | 显式使用 Clang 的 C++23 配置 |
| `cpp20` / `cpp17` | 旧工具链的显式语言标准回退，独立构建目录 |

例如切换 Clang：`cmake --preset clang && cmake --build --preset clang && ctest --preset clang`。
回退时将 `clang` 换为 `cpp20` 或 `cpp17`；不会静默降低所选标准。
也可自行配置，例如 `cmake -S . -B .cache/build/custom -G Ninja -DCMAKE_CXX_STANDARD=20`。
项目默认保持严格警告和 `-Werror`，必要时可显式配置 `-DSYSY_WARNINGS_AS_ERRORS=OFF`。

原来的 Makefile 命令仍作为 CMake 的兼容入口：

```bash
# 默认构建，并将编译器复制到 ./bin/compiler，兼容现有测试脚本与调试配置。
make
# 指定构建并行度；切换预设时会使用独立构建目录。
make PRESET=debug JOBS=4
# 构建并运行 CTest。
make test
# 清理当前预设产物和兼容入口；保留配置缓存。
make clean
# 按需重新生成解析器，或重建并发布原路径下的交叉运行库。
make lexer
make libarm
make librv
```

`make libarm/librv` 会更新 `lib/` 中对应的运行库；若只希望生成到构建目录，使用
`cmake --build --preset default --target sysy_runtime_aarch64 sysy_runtime_riscv64`。
Linux 交叉运行库使用 `aarch64-linux-gnu-gcc` 和 `riscv64-linux-gnu-gcc`，
而非缺少 Linux libc 的裸机工具链。CMake 的 `SYSY_AARCH64_CC/AR`、
`SYSY_RISCV_CC/AR` 缓存变量可覆盖交叉编译器和归档器路径；原脚本继续读取 `toolchains.conf`。
正常构建也会重建已安装交叉工具链对应的运行库。`test.py` 和三个 `*2bin.sh`
优先链接 `.cache/build/default/lib`，不存在该目录时回退到原来的 `lib/`；
切换预设可设置 `SYSY_RUNTIME_DIR=.cache/build/debug/lib`。仓库附带的旧 RISC-V
二进制库依赖 Newlib，不能直接与 Linux libc 混用，因此默认使用源码重建的库。
RISC-V 默认代码地址改为 `0x20000`，兼容发行版 Linux 启动对象的寻址范围，且避开
ELF 头和 note 段；原 `0x90000000` 会让该工具链的静态链接产生重定位溢出。

**测试范围说明：** CTest 检查命令行错误处理、文件路径含空格的词法输出、后端注册、
源码重建运行库的输入输出以及关闭断言时的致命诊断。完整 WSL 环境还会检查三个
链接辅助脚本和 `test.py` 的宿主/AArch64/RV64 链接、执行、答案比较路径。
工具链环境测试使用已知 IR/汇编输入。Lab2 保持原有词法和 AST 样例输出；
Lab3 已接通 SysY 和 tensor 的 LLVM IR 路径；Lab4 在此基础上优化同一份 IR。
Lab5 将同一个中端模块直接编译为 RV64 和 AArch64 汇编；装有对应工具链时，CTest
还会把本编译器的输出与 Linux 运行库链接并交给 QEMU 执行。

### 2.运行你的样例程序

```bash
# 编译出的可执行文件位于./bin目录下，命名为compiler
# 在项目根目录下执行下列命令
./bin/compiler -lexer -o "output_filename" [-O0] "input_filename" #词法分析
./bin/compiler -parser -o "output_filename" [-O0] "input_filename" #语法分析
./bin/compiler -llvm -o "output_filename" [-O0|-O1|-O2|-O3] "input_filename" #中间代码生成
./bin/compiler -S [-march riscv64|aarch64] -o "output_filename" [-O0|-O1|-O2|-O3] "input_filename" #目标代码生成

# 使用gdb调试编译器，以词法分析为例
gdb --args ./bin/compiler -lexer -o "output_filename" [-O0] "input_filename"

# [-Ox]表示代码优化阶段的优化级别
```

### 3.批量测试

命令行格式:

```bash
python3 test.py --group [Basic|Advanced] --stage [llvm|riscv|arm] --opt [0|1|2] 
```

以测试中间代码生成的基础要求，选择优化级别0为例，测试命令为：

```python3 test.py --group Basic --stage llvm --opt 0```

## Lab1. 词法分析

当前已补全 SysY2022 的核心词法规则，并保留框架原有的扩展关键字及 `LL_CONST`
输出约定。三个现有 `.lexer` 预期文件保持不变，已接入 CTest 逐项比较。

```bash
make
# 三个现有样例、词法边界测试和扫描器状态/浮点精度测试。
ctest --preset default -R lexer --output-on-failure
# 单独查看 Token 表；词法错误会输出诊断并返回非零退出码。
./bin/compiler -lexer -o .cache/tokens.txt testcase/lexer/withfloat.sy
```

支持十进制/八进制/十六进制整数、十进制/十六进制单精度浮点数、注释、
关键字、运算符和带转义的运行库字符串；负号独立分词。Tab 按四列对齐，
输出行号从 1 开始、列号从 0 开始。实现约定及验证记录见 `doc/lexer-lab1.txt`。
Lab1 的实现约定不包含后续语义检查。

需要阅读的代码：

- main.cpp : 主函数，你需要了解框架的整体流程以及全局变量, 后续每次实验都需要进行阅读或者编写
- frontend/parser/scanner.h : 定义了词法分析的扫描器类
- frontend/parser/parser.h & parser.cpp : 这部分代码描述了词法分析的流程，有助于帮助你完整理解词法分析的工作原理
- frontend/parser/yacc.y : 只需要阅读开头%token的定义即可，你在词法分析中需要return的枚举类型均来自于该文件开头定义的%token
- interfaces/frontend/token.h : 定义了Token类

__注意：你只需要把绝大多数的注意力放在lexer.l即可，其他的部分可以不用完全理解。__

__如果你没有找到lexer/yacc.h/cpp，这是完全正常的，你只需要使用Makefile进行生成即可。__

需要阅读并编写的代码：

- frontend/parser/yacc.y: 补充你需要使用的 token 声明
- frontend/parser/lexer.l : 编写你想实现的词法正则表达式及对应处理函数

Makefile 中默认选项会默认根据 yacc.y, lexer.l 来更新实现文件（如有更新），在完成 Lab2 前你会注意到 bison 会输出十分多的警告。我们此时暂且忽略它。

完成代码后，以-lexer运行编译器，如果能正确输出lexer测试用例中的每个token，即完成lab1。

## Lab2. 语法分析

已实现整数、浮点、多维数组及嵌套初始化列表、函数参数与调用、语句块、
条件、循环和返回语句，保留框架的 `for`、赋值表达式和逗号表达式扩展。
语句块始终保留独立节点；语法错误返回非零退出码，不输出部分语法树。

```bash
make
ctest --preset default -R '^parser-' --output-on-failure
mkdir -p .temp
./bin/compiler -parser -o .temp/simple.ast testcase/parser/simple.sy
```

三个原有 `.parser` 文件保持不变并逐项比较；结构性质测试覆盖运算符优先级、
结合性、最近 `if` 的 `else` 归属、数组形参、空语句块和错误输入。
所有权约定、兼容扩展及验证记录见 `doc/parser-lab2.txt`。

需要阅读的代码：

- interfaces/frontend/symbol/symbol_entry.h: 符号表项定义。Lab2 中我们暂时还不需要实现符号表，但已经可以开始为一些符号名构建符号表项了。
- frontend/ast/（不含/visitor） ： 分类定义了语法树的节点类
- frontend/ast/visitor/printer/ ： 定义了语法树的打印过程，了解即可

__注意：同样的，你只需要将绝大多数注意力放在yacc.y上。__

__同样，如果你没有找到lexer/yacc.h/cpp，这是完全正常的，你只需要使用Makefile进行生成即可。__

需要阅读并编写的代码：

- frontend/parser/yacc.y : 编写你想要实现的文法定义以及对应的处理函数, 本次实验中只需要构建出语法树即可，不需要其他的额外处理

完成代码后，以-parser运行编译器，如果能正确输出parser测试用例中对应的语法树，即完成lab2。

## Lab3-1. 语义分析

`-llvm` 在生成 IR 前检查作用域、常量、数值运算、函数调用和控制流。
数组支持常量维度、部分下标退化和嵌套/平铺初始化。
`tensor int` / `tensor float` 另检查正整数维度、完整下标、形状与元素类型、
逐元素运算、矩阵乘法及参数/返回值。错误包含源码位置，返回非零状态，不输出部分 IR。
`-parser` 仍只解析并打印 AST，不执行语义检查。

## Lab3-2. 中间代码生成

支持整数、浮点数、数组、短路求值、函数及循环的 LLVM IR 生成。
张量支持整体复制、逐元素运算、标量提升、`@`、`[]` 形参和返回值。

```bash
cmake --preset default
cmake --build --preset default --target legacy-compiler lexer_state_smoke sysy_runtime
ctest --preset default -R '^(lexer-|parser-|lab3-)' --output-on-failure

mkdir -p .temp
bin/compiler -llvm testcase/parser/simple.sy -o .temp/simple.ll
clang .temp/simple.ll .cache/build/default/lib/libsysy_x86.a -o .temp/simple
.temp/simple

python3 test.py --stage=llvm --group=Basic --opt=0
python3 test.py --stage=llvm --group=Advanced --opt=0
```

详见 [Lab3 实现与验证](doc/ir-lab3.txt) 和 [Lab3 双人分工与提交边界](doc/ir-lab3-work-split.txt)。

## Lab4. 中间代码优化

**第一次读中端，从 [Lab4 中文跟读：存放 x 的那格内存消失后，函数怎么返回 x？](doc/lab4-reading.md) 开始。**
只要会读赋值、`if` 和 `return`，就能拿 [这三个小函数](examples/lab4_basics.sy) 对着源码走一遍。
把两份 `.ll` 并排打开，先搜 `@straight`，再搜 `@choose`、`@knownBranch`：

```bash
make
mkdir -p .temp/lab4
bin/compiler -llvm -O0 examples/lab4_basics.sy -o .temp/lab4/before.ll
bin/compiler -llvm -O1 examples/lab4_basics.sy -o .temp/lab4/after.ll
```

| 先猜，再对照 | 在 `after.ll` 里找什么 | 接着读哪段源码 |
| --- | --- | --- |
| `straight()` 返回 7。两次读 `x`，各读到谁？ | `add i32 4, 3` 直接用 4，`ret` 直接用加法结果。 | [`Renaming::rewrite`](middleend/pass/memory_to_register.cpp) |
| `choose(0)` 返回 1，`choose(1)` 返回 2。两次调用怎样共用同一份代码？ | `phi` 按来路选 1 或 2。再追问 `(x+10)*3` 为什么消失了。 | [按箭头找路](middleend/pass/analysis/control_flow_graph.h) → [按使用次数删计算](middleend/pass/remove_unused_definitions.cpp) |
| `knownBranch(6)` 返回 10。为什么块号从 2 跳到 4？ | `take` 的值确定后，只剩加法那条路。 | [`resolveKnownBranches` 与 `MergeRepair`](middleend/pass/remove_unreachable_code.cpp) |

读 C++ 时，从 [`main.cpp`](main.cpp) 搜 `ME::optimize`，再按 [`optimize.cpp`](middleend/pass/optimize.cpp)
里标出的步骤进各文件的 `runOnFunction`。[源码速查](doc/lab4-reading.md#源码速查) 解释常见 C++ 写法，
[断点示例](doc/lab4-reading.md#断点) 可以在编译器里亲眼看到两次读取被换成同一个名字。

### 实验项与源码

按《代码优化》第 2、3 页选项整理。默认及 `-O0` 保留前端生成的中间表示（Intermediate
Representation，IR）；`-O`、`-O1`、`-O2`、`-O3` 均执行 [同一条优化流水线](middleend/pass/optimize.cpp)。
`-llvm` 和两种架构的 `-S` 共享优化结果。

| 评分项 | 在代码中看什么 |
| --- | --- |
| 0.5：控制流图与不可达代码删除 | [建图](middleend/pass/analysis/control_flow_graph.cpp)只看每块第一条终结指令；[清理](middleend/pass/remove_unreachable_code.cpp)从入口出发，删除走不到的块并修正合流输入。 |
| 0.5：删除无人使用的定义 | [使用次数与工作表](middleend/pass/remove_unused_definitions.cpp)：划掉末尾的乘法后，它读取的加法也可能变成零次使用。输入、输出和写内存等动作仍然保留。 |
| 0.5：同块内存提升 | [内存提升](middleend/pass/memory_to_register.cpp)的 `needsIncomingValue`：同一块里先写后读，直接用最近写入的值。 |
| 0.5：完整内存提升 | [必经关系与支配边界](middleend/pass/analysis/dominance_information.h) → [计算支配树和边界](utils/dominance_analyzer.cpp) → [放置 φ 并沿树重命名](middleend/pass/memory_to_register.cpp)，得到静态单赋值形式（Static Single Assignment，SSA）。 |
| 1.5：标量公共子表达式删除（Common Subexpression Elimination，CSE） | [表达式表](middleend/pass/common_subexpression_elimination.cpp)检查算式相同，再检查先前计算是否必经，区分父块和两个平行分支。 |
| 加分 2：循环归纳变量强度削弱（Induction Variable Strength Reduction） | [递推式](middleend/pass/induction_variable_strength_reduction.cpp)用初值和每条回边的差分替代循环内的整数乘法。 |
| 加分 1：循环不变量外提（Loop Invariant Code Motion，LICM），内存操作和调用 | [内存与调用分析](middleend/pass/analysis/memory_effects.cpp)判断读写能否相互影响；[外提](middleend/pass/loop_invariant_code_motion.cpp)根据首次进入条件安排读取、独占写入和纯函数或只读函数调用。 |

### 答辩演示：一份源码看四个现象

打开 [examples/optimization.sy](examples/optimization.sy)。下列命令用本编译器生成两份 IR，
再让 Clang 以 `-O0` 链接运行，便于直接观察本项目做出的改写。

```bash
make
mkdir -p .temp
for level in 0 1; do
    bin/compiler -llvm -O"$level" examples/optimization.sy -o ".temp/optimization-O$level.ll"
    clang -O0 -Wno-override-module ".temp/optimization-O$level.ll" \
        .cache/build/default/lib/libsysy_x86.a -o ".temp/optimization-O$level"
    printf '9 1\n' | ".temp/optimization-O$level"
    printf '0 100000000\n' | ".temp/optimization-O$level"
done
diff -u .temp/optimization-O0.ll .temp/optimization-O1.ll
```

| 函数名 | 输入 `9 1` 时的输出 | 对照优化前后的 IR |
| --- | ---: | --- |
| `sharedProduct` | 30 | 三处乘法变成一处。两个分支都能读到分支前的乘积。 |
| `progression` | 108 | `index` 依次取 3、5、7；`7 * index + 1` 依次是 22、36、50。找循环头里的初值 22 和回边上的 `add` 14。 |
| `stableMemory` | 145 | 在 `Block6` 找 `call i32 @twiceAt`、`store` 和 `load`：首次条件为真才执行一次，回边直达 `Block2`。 |
| `changingMemory` | 93 | 调用者把同一个数组传了两次，本轮的写入会改变下轮的读取。三种操作都留在循环中。 |

第二组输入输出依次为 `30、0、0、0`。循环执行零次，即使下标很大，也只在进入循环体的路径上才访问元素。
阅读 IR 时按跳转标签追踪回边：新建的入口块可能打印在循环之后，执行顺序由跳转决定。

### 验证

```bash
make test
python3 optimize_test.py                    # 原课堂脚本
python3 tests/lab4_test.py                 # 全部 11 个优化样例，IR 写入 test_output/
python3 tests/lab4_test.py --suite properties  # 运行答辩示例，核对结果与 IR 中指令的位置
python3 tests/lab4_test.py --functional 3  # 使用 -O3 执行 Basic 和 Advanced
python3 tests/lab4_differential.py         # 生成程序，与独立编译的 C 版本对照
python3 tests/lab4_differential.py --seed 9

for group in Basic Advanced; do
    for level in 0 1 2; do
        python3 test.py --stage=llvm --group="$group" --opt="$level"
    done
done
```

查看程序优化前后的变化，可用含循环和多路分支的 `complex_phi.sy`：

```bash
mkdir -p .temp
bin/compiler -llvm -O0 testcase/optimize/mem2reg/complex_phi.sy -o .temp/before.ll
bin/compiler -llvm -O1 testcase/optimize/mem2reg/complex_phi.sy -o .temp/after.ll
diff -u .temp/before.ll .temp/after.ll
```

对比循环头的 `phi`：初次进入时取初值，下一轮取回边上的更新值。
自动测试还覆盖多条回边、负步长、二维子数组别名、递归调用的读写影响、提前退出和动态张量形状检查。
算法、实验数据及复现方法见 [Lab4 实现与验证](doc/ir-lab4.txt)。

## Lab5. 后端代码生成

`-S` 直接把中端 IR 转为机器中间表示（Machine IR，MIR），再做寄存器分配、栈帧处理和汇编输出。
生成汇编只需本项目的编译器；交叉 GCC 和 QEMU 分别负责链接与执行。四档优化级别与 `-llvm` 一致。

| 目标 | `-march` 名称 | Linux 调用约定 |
| --- | --- | --- |
| RISC-V 64 | `riscv64`（默认）、`riscv`、`rv64` | LP64D |
| AArch64 | `aarch64`、`arm64`、`armv8` | AAPCS64 |

沿用 Lab4 的 `complex_phi.sy`，对照两个架构怎样处理循环回边上的多路赋值：

```bash
make test
mkdir -p .temp
src=testcase/optimize/mem2reg/complex_phi.sy

bin/compiler -S -O2 "$src" -o .temp/complex_phi.rv64.s
bash rv2bin.sh .temp/complex_phi.rv64.s .temp/complex_phi.rv64
qemu-riscv64 .temp/complex_phi.rv64

bin/compiler -S -O2 -march aarch64 "$src" -o .temp/complex_phi.arm64.s
bash arm2bin.sh .temp/complex_phi.arm64.s .temp/complex_phi.arm64
qemu-aarch64 .temp/complex_phi.arm64
```

两份程序都应依次打印 `5400000`、`5399991`，退出码为 `0`。`-S` 也支持
`-march=aarch64`；省略 `-o` 时标准输出可以直接送入汇编器。

```bash
ctest --preset default -R '^lab5-' --output-on-failure
python3 test.py --stage riscv --group Basic --opt 0
python3 test.py --stage arm --group Advanced --opt 2

for arch in riscv64 aarch64; do
    python3 tests/lab5_test.py --target "$arch" --functional  # 两组功能样例，默认跑 -O0 至 -O3
    python3 tests/lab5_test.py --target "$arch" --optimize    # 11 个优化样例
    python3 tests/lab5_test.py --target "$arch" --abi-sweep   # GCC 与 SysY 双向调用
done
python3 tests/lab5_differential.py --count 1024  # 与 Clang 独立编译的 C 程序对照
python3 tests/lab5_differential.py --pressure    # 循环置换、递归、整数与浮点寄存器溢出
```

为 `tests/lab5_test.py` 指定 `--functional --case 'Advanced/70_*' --opt 2` 可单独重放一个功能用例。额外的
`--stress` 模式测试长距离跳转和大栈帧；大栈帧用例为 QEMU 客体预留 10 GiB
虚拟栈，仅访问少量页面。详见 [后端导览](backend/README.md) 和
[Lab5 设计与实测](doc/backend-lab5.txt)。
