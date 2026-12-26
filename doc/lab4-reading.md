# Lab4 跟读：存放 x 的那格内存消失后，函数怎么返回 x？

先看这三行。你能算出答案是 7，就可以开始读中端了。

```c
int x = 4;
x = x + 3;
return x;
```

把手指放在第二行右边的 `x` 上：它读到第一行的 **4**。再指向第三行的 `x`：它读到第二行的
**加法结果**。两次都知道该拿谁，程序就能直接把数交给下一步，省去写回内存再读出来的动作。
这就是我们要在编译器源码里找到的第一种改写。

| 想搞明白的问题 | 跟哪段程序走 | 在源码里找到这个名字 |
| --- | --- | --- |
| [编译器怎么知道每次读取的值？](#直线) | `straight` | [`Renaming::rewrite`](../middleend/pass/memory_to_register.cpp) |
| [两条路在同一行汇合怎么办？](#分支) | `choose(0)` 和 `choose(1)` | [`ControlFlowGraph::build`](../middleend/pass/analysis/control_flow_graph.cpp)、[`placeMerges`](../middleend/pass/memory_to_register.cpp) |
| [为什么有时删一条算式，有时删整条路？](#清理) | `discarded`、`knownBranch` | [`RegisterUsage`](../middleend/pass/remove_unused_definitions.cpp)、[`MergeRepair`](../middleend/pass/remove_unreachable_code.cpp) |
| [两条路上的乘法能共用吗？](#复用) | `sharedProduct` | [`findReusableResult`](../middleend/pass/common_subexpression_elimination.cpp) |
| [循环里为什么有 22 和 14？](#递推) | `progression(9)` | [`findNaturalLoops`](../middleend/pass/analysis/natural_loop.cpp)、[`LoopReduction`](../middleend/pass/induction_variable_strength_reduction.cpp) |
| [两个数组形参为什么会让读写留在循环里？](#外提) | `stableMemory` 和 `changingMemory` | [`findMovableOperations`](../middleend/pass/analysis/memory_effects.cpp)、[`EntryGuard`](../middleend/pass/loop_invariant_code_motion.cpp) |

第一次读，跟着前三行表格就能走完一个无循环函数的主要改写。读到 C++ 符号时可以翻到
[源码速查](#源码速查)，想看编译器里的真实数据可以[停在替换前](#断点)。

## 起步

**先认清正在读哪一个程序。** [`lab4_basics.sy`](../examples/lab4_basics.sy) 是要编译的程序，
[`main.cpp`](../main.cpp) 是编译器自己的入口。两者各有一个 `main`。编译器要考虑函数中所有可能的路线，
运行生成的程序时每次调用才实际走其中一条。

```text
lab4_basics.sy  →  Lab3 生成中间表示  →  Lab4 改写这份表示  ┬→  -llvm：打印到 .ll
                                                            └→  -S：交给 Lab5 生成汇编
```

中间表示（intermediate representation，IR）把长语句拆成“读一个数、做一次加法、跳到某处”
这样的小指令。`.ll` 是这份 IR 的文本形式。中端改写的是这些指令。每次看一项优化，都可以问：
**省掉了什么工作？换一条路、换一个输入，凭什么还能保持程序对外的行为？**
例如，局部变量可以少写几次，但返回给调用者的数、调用者之后能读到的数组内容，以及输入输出的次序都要保持。

先在仓库根目录执行下面的命令。
环境安装见 [README 的编译说明](../README.md#1编译)；也可以先用本页贴出的指令跟读。

```bash
make
mkdir -p .temp/lab4
bin/compiler -llvm -O0 examples/lab4_basics.sy -o .temp/lab4/before.ll
bin/compiler -llvm -O1 examples/lab4_basics.sy -o .temp/lab4/after.ll
```

在编辑器里并排打开 `before.ll` 和 `after.ll`，搜索 `@straight(` 的第一处 `define`。
`declare` 只告诉编译器“有这样一个函数可以调用”，比如打印整数的 `putint`；`define` 后面才有函数体。
大写 `-O` 后的数字是优化级别，小写 `-o` 后是输出文件。这里 `-O0` 保留 Lab3 的结果；
`-O`、`-O1`、`-O2`、`-O3` 都执行 [`ME::optimize`](../middleend/pass/optimize.cpp) 里的同一套步骤。

如果想立即核对结果，下面让 Clang 把两份 IR 分别和运行库链接成可执行程序。两次都给
**Clang** 传 `-O0`，我们要看的变化已经由**本项目的编译器**写进 `.ll`。

```bash
for name in before after; do
    clang -O0 -Wno-override-module ".temp/lab4/$name.ll" \
        .cache/build/default/lib/libsysy_x86.a -o ".temp/lab4/$name"
    ".temp/lab4/$name"
done
```

每次依次打印四行：`7`、`1`、`2`、`10`，对应 `straight()`、`choose(0)`、`choose(1)`、`knownBranch(6)`。
源程序里的 `putch(10)` 负责换行，最后的 `return 0` 是交给操作系统的退出状态。
终端还可能显示运行库写到标准错误流的 `TOTAL` 计时信息，程序的数字输出在标准输出流里。

## 直线

### 像读赋值语句那样读第一份 IR

先认两个前缀：`@straight` 的 `@` 标记整个文件里可引用的名字，比如函数和全局变量；
`%` 开头的是当前函数里的名字，比如 `%reg_1` 和跳转目标 `%Block1`。
`i32` 是 32 位整数，`ptr` 是地址。`%reg_1` 这样的名字叫虚拟寄存器（virtual register）：
给一个结果贴的标签，结果既可以是数，也可以是地址。最后放到机器的哪里，留给后端决定。
下面分号之后是讲解；印出来的名字随程序改动可能变化，认准指令和它使用的名字。

```llvm
define i32 @straight()                 ; 返回一个整数，括号里没有参数
{
Block0:
    %reg_1 = alloca i32                ; 给 x 留一格，%reg_1 是这格的地址
    br label %Block1                   ; 跳到 Block1
Block1:
    store i32 4, ptr %reg_1            ; 往这格写 4
    %reg_2 = load i32, ptr %reg_1      ; 从这格读，给读出的 4 起名 %reg_2
    %reg_3 = add i32 %reg_2, 3         ; 给加法结果起名 %reg_3
    store i32 %reg_3, ptr %reg_1       ; 把加法结果写回这格
    %reg_4 = load i32, ptr %reg_1      ; 再读一次，给这次的结果起名 %reg_4
    ret i32 %reg_4                     ; 返回第二次读到的数
}
```

**分清地址和内容。** 两次 `store` 的目标都是 `%reg_1`，变的是格里的数。
第一次读出的 `%reg_2` 始终指那次读到的 4。就像把黑板上的数抄到纸上，后来擦掉黑板，
纸上抄下的数还在。

从一个标签开始顺序执行，到跳转 `br` 或返回 `ret` 为止，这样一段叫**基本块**（basic block）。
这里有两个块。Lab3 的 [`ASTCodeGen::allocate`](../middleend/visitor/codegen/ast_codegen.cpp)
把固定大小的局部空间安排在入口 `Block0`，[函数正文](../middleend/visitor/codegen/stmt_codegen.cpp) 从 `Block1` 开始。
“同块”说的是 `x` 的**读写**：每次读之前，在同一块里已经有一次写。

### 跟着编译器的两张表走

打开 [`memory_to_register.cpp`](../middleend/pass/memory_to_register.cpp)，从底部
`MemoryToRegisterPass::runOnFunction` 看起。一次以某种改写为目标的处理叫优化遍历（pass）。
这一遍叫内存提升（memory to register，mem2reg）。把 `%reg_2` 简写成 `r2`：

1. `findCandidates` 在入口找到 `r1` 指向的一格整数。`inspectAccess` 查遍所有用到这个地址的地方。
   这里全是相同类型的直接读写；若把地址交给另一个函数，那个函数也能改格里的数，就得保留内存。
2. `Renaming::run` 发现每次读都能在本块找到来源，走第一个分支。跟进 `rewrite`，
   每遇到一行就更新下表。先遮住最后两列，自己试填一次。

| 扫到的指令 | 此刻再读 x 该用谁？`currentValue` | 新登记的替换 `replacements` |
| --- | --- | --- |
| `store 4` | `4` | — |
| `r2 = load` | `4` | 以后读 `r2` 就读 `4` |
| `r3 = add r2, 3` | `4`，加法只产生新结果 | — |
| `store r3` | `r3` | — |
| `r4 = load` | `r3` | 以后读 `r4` 就读 `r3` |

3. [`Replacements::apply`](../middleend/pass/instruction_operands.cpp) 在所有**使用处**换名字。
   加法原来读 `r2`，现在读 4；返回原来读 `r4`，现在读 `r3`。在 `after.ll` 找到：

```llvm
Block1:
    %reg_3 = add i32 4, 3
    ret i32 %reg_3
```

把第二步放大，看看 `rewrite` 遇到 `%reg_2 = load i32, ptr %reg_1` 时真正执行的四行 C++：

```cpp
VariablesByAddress::iterator source = variables.find(load->ptr);
if (source == variables.end()) return false;
replacements.add(load->res, source->second.currentValue);
return true;
```

`variables` 是按地址查记录的表。拿 `load->ptr`（`r1`）去找，找到的那行里，`second` 是这格的记录，
`currentValue` 此刻为 4。所以第三行登记的是 `r2 → 4`，**查表靠地址，改名改的是读出的结果**。
这里的 `true` 是答复调用方 `eraseInstructionsIf`：“这条读取已处理，可以删了。”
如果查到 `end()`，说明这格要留在内存中，返回 `false` 保留原指令。

**为什么还看得到加法？** 这一步回答的是“这次读到谁”。编译时直接把 `4 + 3` 算成 `7`
叫常量折叠（constant folding），是另一个问题。这里的流水线保留了这条 `add`。
想看同一条指令在 C++ 里的样子，找 [`ArithmeticInst`](../middleend/module/ir_instruction.h)：
`lhs` 和 `rhs` 是左、右输入，`res` 是结果名，改写的是 `lhs`。

## 分支

### 先各走一遍，再把两次走法画在一起

```c
int choose(int flag) {
    int x = 1;
    if (flag) x = 2;
    int discarded = (x + 10) * 3;
    return x;
}
```

`flag` 为 0 走假分支，非零走真分支。**每个函数重新编号。** 刚才 `straight` 的 `%reg_1`
是 `x` 的地址，到了 `before.ll` 的 `choose` 中，`%reg_1` 就是传进来的 `flag`，
`%reg_2`、`%reg_3`、`%reg_6` 分别是 `flag`、`x`、`discarded` 的地址。
找 `store i32 1` 就能锁定 `x`。把每块末尾的 `br` 画成箭头，得到控制流图（control-flow graph，CFG）。
下图中 `B1` 就是 `Block1`。

```text
          B0  准备局部空间和参数
           ↓
          B1  x = 1，判断 flag != 0
           ├── 真 ──→ B2  x = 2
           │           ↓
           └── 假 ──→ B3  读 x 算 discarded，再读 x 返回
```

| 这次调用 | 经过的块 | 进入 B3 的最后一步 | 两次读取的 x |
| --- | --- | --- | --- |
| `choose(0)` | B0 → B1 → B3 | B1 → B3 | 都是 1 |
| `choose(1)` | B0 → B1 → B2 → B3 | B2 → B3 | 都是 2 |

沿箭头看去向叫找后继（successor），逆箭头看来路叫找前驱（predecessor）。
在 [`ControlFlowGraph`](../middleend/pass/analysis/control_flow_graph.h) 里，这两张表分别是
`successors` 和 `predecessors`。这里 `successors[1] = {2,3}`，`predecessors[3] = {1,2}`。
分析函数定义时，`flag` 代表任意传入值。虽然 `main` 两处调用明写了 0 和 1，这里仍生成
**同一份**函数体，留给每次调用自己选路。

### 把“从哪里来”写进指令

看 `after.ll` 中的 `choose`。`icmp ne` 做整数“不等于”比较，结果用一位整数 `i1` 表示。
`br i1` 后依次是条件、真目标、假目标。按上表分别走一遍：

```llvm
Block1:
    %reg_5 = icmp ne i32 %reg_1, 0
    br i1 %reg_5, label %Block2, label %Block3
Block2:
    br label %Block3
Block3:
    %reg_11 = phi i32 [ 1, %Block1 ], [ 2, %Block2 ]
    ret i32 %reg_11
```

合流指令 **φ**（phi）就是上表最后两列：方括号里写 `[值, 前驱标签]`，按刚走过的边选一项。
从 B1 直接来取 1，从 B2 来取 2。读者常问：“B2 只剩跳转了，怎么还看得出它写过 2？”
答案就在 `[ 2, %Block2 ]`。按标签找这一项，方括号在文本里的前后顺序都可以。
在 [`PhiInst::incomingVals`](../middleend/module/ir_instruction.h) 里，查找方向正好是 `标签 → 值`。

给每个结果名在代码里只留一处定义，叫静态单赋值（static single assignment，SSA）。
`-O0` 里的寄存器名已经各有一处定义，`x` 的多次赋值藏在同一地址上的 `store` 中。
提升后，赋值之间的关系直接通过值和 φ 表达。**静态**说的是代码写了几处；同一条指令在循环里可以执行很多遍。

### 代码怎么选中 B3，又怎么填上两个值？

先做个小实验：用手遮住 B2，看看从入口还能走到 B3 吗？能。再遮住 B1 呢？所有路都断了。
从入口到 B3 的**每条路**都经过 B1，就说 B1 **支配**（dominate）B3。B1 是到 B3 前最后一个
必经块，叫直接支配者（immediate dominator）。以入口 B0 为根，对其余每一块，
从它的直接支配者向它画一条箭头，就得到支配树（dominator tree）。

```text
控制流图的边（能直接跳到谁）       支配树的边（谁是最近的必经点）
0 → 1                             0 → 1
1 → 2，1 → 3                      1 → 2，1 → 3
2 → 3                             2 和 3 是兄弟
```

**必经 B1 只保证执行过 `x = 1`。** 走过 B2 就会覆盖它。B2 能把自己的值带到 B3，
而另一路也能绕开 B2 到达 B3。这个“刚走出必经范围”的位置是 B2 的支配边界（dominance frontier）。
这里 B3 一进来就需要旧值，所以值得放一条 φ。沿着 [`memory_to_register.cpp`](../middleend/pass/memory_to_register.cpp) 的四个名字核对：

| 位置 | 代码要回答的问题 | 对 x 得到什么 |
| --- | --- | --- |
| `Variable::recordAccess` | 哪些块写过？哪些块在本块第一次写之前就要读？ | 写入块 1、2；需要读入值的块 3 |
| `markLiveEntries` | 从哪里带进来的值会在被覆盖前读到？ | 从 3 逆推，遇到写过的 1、2 就停，标记 3 |
| `placeMerges` | 哪个候选汇合处真的需要这个值？ | 在 3 预建一条结果名为 `%reg_11` 的 φ，先留空输入 |
| `renameAlongDominatorTree` | 每个读取该用谁？每条来路送来什么？ | 两个 `load` 的结果 `%reg_7`、`%reg_10` 都改用 `%reg_11`；两条边分别填入 1、2 |

**沿支配树继承值，沿控制流图的边给 φ 填值。** 本实现用一摞待办卡，
后压入的先拿，实际处理顺序是 B0、B1、B3、B2。处理 B1 时已经填了 `[1, B1]`；
处理 B3 时可以先用 φ 的名字。切到兄弟 B2 前，`history` 把 `x` 从 φ 的结果恢复为 1，
再处理 `x = 2`，补上 `[2, B2]`。这就解释了为什么编译器能先处理 B3，程序运行时却能先经过 B2。

想深入求树算法，先读 [`DominanceInformation` 的三张小表](../middleend/pass/analysis/dominance_information.h)，
再读 [`DominanceAnalyzer::solve`](../utils/dominance_analyzer.cpp) 的两臂例子。那里有意换了一张图，
用它区分“搜索时第一次从哪里来”和“所有路上都得经过哪里”。

## 清理

### 路走得通，算出来却没人用

在 `choose` 中，`discarded` 这格只写过一次。内存提升把写入去掉后，B3 **中途**长这样。
这是优化器刚做完提升时的片段，`after.ll` 里看到的是全部步骤完成后的结果。

```llvm
%reg_11 = phi i32 [ 1, %Block1 ], [ 2, %Block2 ]
%reg_8 = add i32 %reg_11, 10
%reg_9 = mul i32 %reg_8, 3
ret i32 %reg_11
```

每个等号左边是一个定义（definition），右边每读一次这个名字就算一次使用（use）。
`ret` 也读一个名字。拿笔划掉无人读取的计算，每划掉一行就减去这一行对输入的使用：

| 操作 | `%reg_11` 被读几次 | `%reg_8` 被读几次 | `%reg_9` 被读几次 | 下一条划谁 |
| --- | ---: | ---: | ---: | --- |
| 先数一遍 | 2 | 1 | 0 | 乘法 |
| 划掉乘法 | 2 | 0 | 0 | 加法 |
| 划掉加法 | 1 | 0 | 0 | 到此为止，返回要读 `%reg_11` |

[`RemoveUnusedDefinitionsPass`](../middleend/pass/remove_unused_definitions.cpp) 用工作表（worklist）
`pending` 装下一步要划掉的指令。若把右边换成 `getint()`，即便结果没人读，调用也会消耗一个输入，
下一次读到的数就变了。这种结果值之外可观察到的影响叫**副作用**（side effect）。这一步会保留调用。

### 路本身就走不到

换看 `knownBranch(6)`。`take` 只被写过一次，值为 1。对照 [`optimize.cpp`](../middleend/pass/optimize.cpp)
前三步，想一想为什么同一个 `RemoveUnreachableCodePass` 出现两次：

| 时刻 | 编译器在 B1 看到什么 | B4 怎么返回 |
| --- | --- | --- |
| 第一次清理 | 读 `take` 的格子，用读出的数与 0 比，先留两条路 | 读 `x` 所在的格子 |
| 内存提升后 | `icmp ne i32 1, 0`，可以看出条件恒真 | 用 φ 从 B2 的 `n + 4` 和 B3 的 `n - 4` 里选 |
| 第二次清理 | B1 只跳到 B2，B3 从入口走不到，整块消失 | 只剩 B2 一种来路，直接返回 `n + 4` 的结果 |

改跳转的是 [`resolveKnownBranches`](../middleend/pass/remove_unreachable_code.cpp)，修 φ 的是同文件的
`MergeRepair`。此时比较指令还在，等后面数使用次数才轮到它。最后留下的块号是 0、1、2、4。
只看编号会觉得少了一块，跟着 `br` 走就会发现路是通的。

### 改一行，猜哪条指令会留下

每次练习从原样例另存一份副本，只改副本里的 `choose`。后面的断点演示还要用原来的编号。

```bash
cp examples/lab4_basics.sy .temp/lab4/try.sy
```

**第一题**：把 `choose` 末尾的 `return x;` 换成 `return discarded;`。加法和乘法还会消失吗？
保存副本，先猜四行输出，再运行这组命令，打开 `try.ll` 搜 `@choose`：

```bash
bin/compiler -llvm -O1 .temp/lab4/try.sy -o .temp/lab4/try.ll
clang -O0 -Wno-override-module .temp/lab4/try.ll .cache/build/default/lib/libsysy_x86.a -o .temp/lab4/try
.temp/lab4/try
```

<details>
<summary>对照答案：从 return 倒着追</summary>

输出依次是 `7、33、36、10`。返回要读乘法，乘法要读加法，加法要读 φ。三个结果都有读者，
所以 `add` 和 `mul` 都留下来。原来那次把乘积写进 `discarded` 的 `store` 仍然由内存提升去掉。

</details>

**第二题**：重新复制原样例，在 `if (flag)` 前插入一句 `flag = 1;`。提升让条件显出真值，
下一次清理只留下 B1 → B2。B3 仍能从 B2 到达，它的 φ 应该怎么改？
再从原样例出发，直接把判断写成 `if (1)`，过程又有什么区别？

<details>
<summary>对照答案：先划边，再看值</summary>

划掉的是 B1 → B3，所有块仍然可达。φ 要删掉 `[1, B1]`，只剩 `[2, B2]`，于是直接返回 2。
这正是 `Reachability::hasEdge` 检查一条边的理由：光查两个端点都还在，会把过时的输入留在 φ 里。

直接写 `if (1)` 时，第一次清理就看得见常数，先划掉 B1 → B3，提升时可以直接用 2。
两种写法最终都打印 `7、2、2、10`，前者经历了“先放 φ 再删 φ”，后者一开始就省下了这条 φ。

</details>

## 复用

换到 [`optimization.sy`](../examples/optimization.sy)。这里有乘法、循环、数组和函数调用。
沿用刚才的 `make` 结果，先生成两份 IR，再用 `printf` 把同样的两组输入分别交给它们：

```bash
mkdir -p .temp/lab4
for level in 0 1; do
    bin/compiler -llvm -O"$level" examples/optimization.sy -o ".temp/lab4/loops-O$level.ll"
    clang -O0 -Wno-override-module ".temp/lab4/loops-O$level.ll" \
        .cache/build/default/lib/libsysy_x86.a -o ".temp/lab4/loops-O$level"
    printf '9 1\n' | ".temp/lab4/loops-O$level"
    printf '0 100000000\n' | ".temp/lab4/loops-O$level"
done
```

| 上界、下标 | `sharedProduct` | `progression` | `stableMemory` | `changingMemory` |
| --- | ---: | ---: | ---: | ---: |
| `9 1` | 30 | 108 | 145 | 93 |
| `0 100000000` | 30 | 0 | 0 | 0 |

先找 `@sharedProduct`。`-O0` 的函数体里有三条整数乘法 `mul i32`。运行一次，先算分支前的
`p = left * right`，再算走到的那一边，所以**代码里有三处，一次调用执行两次**。
`-O1` 保留一条乘法，两边改成 `p + p` 和 `p - p`。`3 < 5` 时走加法，`15 + 15 = 30`。

这叫公共子表达式删除（common subexpression elimination，CSE）。
读 [`common_subexpression_elimination.cpp`](../middleend/pass/common_subexpression_elimination.cpp) 时把判断拆开：

1. **算式相同吗？** `binaryExpression` 把能交换的输入排成统一顺序，`left * right` 与
   `right * left` 查到同一项，减法则保留左右次序。内存提升先把各次 `load` 的结果还原成同一对参数名。
2. **走到这里一定已经算过吗？** `findReusableResult` 检查前面算出 `p` 的块是否支配当前块。
   若只有两个平行分支各算一次，即使文本里先印出了左边，走右边也拿不到左边的结果。
   这个对照例在 [`tests/lab4_test.py`](../tests/lab4_test.py) 中叫 `sibling products`。

## 递推

### 先找到哪一段会重复

在 `loops-O1.ll` 里搜 `@progression`。只抄 `br`，画出下面的图：

```text
B0 → B1 → B2 ── true ─→ B3 → B4
          ↑                  │
          └──────────────────┘
B2 ── false ─→ B5
```

从外面进来先到 B2；到 B4 也必经 B2。B4 → B2 叫**回边**（back edge），B2 是循环头（header）。
[`findNaturalLoops`](../middleend/pass/analysis/natural_loop.cpp) 从 B4 **逆着**前驱找，
到 B2 停下，成员是 B2、B3、B4。这种有一个必经入口的循环叫自然循环（natural loop）。
B5 是返回块，它和循环头连着，却走不到回边。B1 是从外面送来初值的块。

### 从下一轮减去这一轮

`index` 从 3 起，每轮加 2。这类按更新规律走的量叫归纳变量（induction variable）。
用 `i` 表示 `index`。程序要把每轮的 `position = 7*i + 1` 加进 `sum`。

```text
第一次：7*3 + 1 = 22
变化量：(7*(i+2) + 1) - (7*i + 1) = 14
所以：  下一轮 position = 这一轮 position + 14
```

相邻两轮的变化量叫差分（finite difference）。用逐轮加法维护这个结果，
叫归纳变量强度削弱（induction variable strength reduction）。
注意图里是在 **B2 判断以后**才可能进入 B3 累加。按 `limit = 9` 手算：

| 第几次到 B2 | 从哪个块来 | `index` | `position` | 此时的 `sum` | 接下来 |
| ---: | --- | ---: | ---: | ---: | --- |
| 1 | B1 | 3 | 22 | 0 | B3 加 22 |
| 2 | B4 | 5 | 36 | 22 | B3 加 36 |
| 3 | B4 | 7 | 50 | 58 | B3 加 50 |
| 4 | B4 | 9 | 64 | 108 | `9 < 9` 为假，去 B5 返回 108 |

在 `-O1` 的 B2 和 B4 分别找这两行，第一行选“本轮用谁”，第二行算“回去带谁”：

```llvm
%reg_11 = phi i32 [ 22, %Block1 ], [ %reg_20, %Block4 ]
%reg_20 = add i32 %reg_11, 14
```

这两行互相引用，**起点是从 B1 来的 22**，因此第一次就能算。B2 另外两条 φ 分别给
`sum` 和 `index` 选值。每次一起按刚走过的边取输入。B4 已经算出 64，B2 却选择了出口；
**四次判断、三次累加**。这是运行时的轨迹。编译器只从 `i + 2` 和 `7*i + 1` 推出差分，与上界的输入无关。

回到 [`LoopReduction::run`](../middleend/pass/induction_variable_strength_reduction.cpp)：
`inspectMerge` 认出步长为 2 的 `i`；`inspectArithmetic` 顺着 `i → 7*i → 7*i+1` 找到值得维护的末项；
`buildRecurrences` 为末项建 φ。原来的 `7*i` 此时刚失去使用者，最后的无用定义删除才划掉这条乘法。
这和 `choose` 里划掉 `x+10` 的机制相同。

**自己推一步：** 把 `examples/optimization.sy` 另存为 `.temp/lab4/step.sy`，只把 `index + 2` 改成
`index + 1`。上界仍为 9，初值、差分和返回值分别是多少？用前面编译副本的命令，把文件名里的
`try` 换成 `step`，运行时输入 `9 1`，关注第二行。

<details>
<summary>对照答案：变的是步长</summary>

初值仍是 22，差分是 7，`index` 取 3、4、5、6、7、8 时依次加 22、29、36、43、50、57，
一共 237。要是循环有两条不同步长的回边，就要按各自走过的路更新。看同文件的 `selectDifference`：
两路已经在回到循环头以前汇合时，另用 φ 选本次要加的差分。

</details>

## 外提

### 地址一样，读出的数也一样吗？

编译器希望把每轮都做、结果相同的工作挪到循环外，这叫循环不变量外提
（loop-invariant code motion，LICM）。先看两个函数的真实读写，再决定这一步是否合适。

| 问题 | `stableMemory(values, 1, 9)` | `changingMemory(values, values, 9)` |
| --- | --- | --- |
| 每轮从哪里读？ | 直接读 `values[1]`；`twiceAt` 也读这个元素 | 直接读 `source[0]`；`twiceAt` 也读这个元素 |
| 每轮往哪里写？ | 函数自己的 `saved[0]`，写进去的始终是 10 | `target[0]`，写进去的是当前轮号 |
| 下一轮能读到上轮写的数吗？ | 两个数组独立，`values[1]` 仍是 5 | 两个名字指向同一数组，本轮的写入会改变下一轮的读取 |
| 手算结果 | `9 × (5 + 10) + 10 = 145` | 依次读 3、0、1、…、7，总和乘 3，得到 93 |

多个名字指向同一块内存，称为别名（alias）。分析 `changingMemory` 的函数体时，编译器要兼顾
`source` 和 `target` 指向同一数组、指向不同数组这两种调用。`main` 恰好传了同一个数组两次。
如果每轮都复用初次读到的 3，就会算成 `9 × (3 + 6) = 81`，和实际的 93 相差 12。

打开 [`memory_effects.cpp`](../middleend/pass/analysis/memory_effects.cpp)。`AddressBook` 用“哪个对象、
第几格”记位置。`FunctionSummary` 把 `twiceAt` 的行为归纳为“读第 0 个形参指向的数组，元素位置待定”。
到调用处，`atCall` 把这个形参换成本次传进来的数组。即使实参写了常数 0，这里沿用的仍是“可能读数组中任意一格”
的摘要。`findMovableOperations` 再把调用和直接读写放在一起检查。`saved[0]` 在循环中只有那一处写，
循环结束后才读；若每轮都会写同一个值，就有机会只写一次。

### 读数稳定，还要问第一次会不会进循环

第二组输入 `0 100000000` 故意让循环跑零轮。`values` 只有三个元素，原程序此时直接跳过循环体，
保留 `saved[0]` 的初值 0。如果先读数组再判断，就会额外访问一个很远的地址。
在 `loops-O1.ll` 的 `stableMemory` 里，按 `br` 把实际路线连起来：

```text
B1: saved[0] = 0，算地址，检查 0 < limit
    true  → B6: 调 twiceAt → 写 saved[0] → 读 values[position] → B7
    false ─────────────────────────────────────────────────────→ B7
B7: 按来路选好循环体要用的两个值 → B2
B2: round < limit ?
    true  → B3: 累加 → B4: 更新 round → B2
    false → B5: 读 saved[0]，加上 sum，返回
```

对着 [`LoopMotion::run` 和 `EntryGuard`](../middleend/pass/loop_invariant_code_motion.cpp) 找三个位置：

- **判断前 `BeforeTest`**：B1 里的 `getelementptr`（GEP）只算地址，相当于找格子的编号。
  真正取出格里的数是另一个动作 `load`。
- **确定会进入 `OnEntry`**：B6 是工作块。B1 先拿 `round` 的初值 0 试算条件，成立才走 B6。
  B7 的 φ 在这条路上接收真正的读数；跳过 B6 时取占位值 0，此时也会跳过使用这些值的 B3。
- **逐轮执行 `InLoop`**：B2 仍要用本轮的 `round` 判断，B3、B4 每轮更新总和和计数。
  回边直达 B2，绕过 B6。`.ll` 里 B6 印在 B5 的 `ret` 之后，沿箭头就能解释它为什么仍会执行。

在 `changingMemory` 的 B3 里还能找到 `load`、`call i32 @twiceAt` 和 `store`。
对比这两个函数，能把“输入是否固定”“读到的内容是否固定”“原先是否一定会执行”三个判断分开。

<details>
<summary>如果只改 main，另传一个独立的 target 数组呢？</summary>

在 `optimization.sy` 的副本里给 `main` 增加 `int other[1] = {0};`，把最后一次调用改成
`changingMemory(values, other, limit)`。输入 `9 1`，最后一行就变成 81：这次写入的是 `other[0]`，
`values[0]` 一直为 3。再看 `changingMemory` 的 IR，三种操作仍留在循环里。这一遍优化按函数
定义生成一份通用代码，能同时处理上面两种传参方式。

</details>

### 串起来看：为什么先外提，再做递推？

为了先看懂循环头的 φ，上面先讲了递推。真正的 [`optimize.cpp`](../middleend/pass/optimize.cpp)
先做外提。打开 [`cooperating_loop_passes`](../tests/lab4_test.py)，找 `guarded recurrence` 这个小程序：
`index` 从 1 开始，每次加 2；每轮先用 `factor = read(input)` 取系数，再把 `index * factor` 加进总和。

1. 在循环里看到 `call` 时，系数每轮都由这条调用产生。内存分析确认 `input` 在循环中只读，
   外提把调用移到受第一次判断保护的块里。进入循环体后，`factor` 现在是循环外就准备好的值。
2. 强度削弱于是可以推出：`index * factor` 从 `factor` 起步，每轮增加 `2 * factor`。
   即使 `factor` 由用户在运行时输入，**每轮都一样**这个事实已经够用。
3. 输入 `7 5` 时，乘积依次为 5、15、25。每轮还要加上 `limits[2]` 的 4，输出就是
   `(4 + 5) + (4 + 15) + (4 + 25) = 57`。循环中写过 `limits[1] = factor + 1`，所以最终返回 6。
   改成 `1 5`，循环体执行零次，打印 0，返回的则是 `limits[1]` 原来的 11。

在测试的预期结果里，`"57\n6"` 最后一行记退出状态。若只看终端里打印的 57，就看不到那次写入的作用。

## 源码速查

### 一条指令在 C++ 的哪里？

从 [`main.cpp`](../main.cpp) 搜 `ME::optimize`，再看 [`optimize.cpp`](../middleend/pass/optimize.cpp)。
`.h` 通常放字段、接口和阅读提示，`.cpp` 放具体过程。遇到一个 `XxxPass`，在对应的 `.cpp` 里
**先搜 `runOnFunction`**，按它的调用顺序往上读。分析给出事实，改写才会动程序。

| 从大到小 | 找哪个字段 | 在 `choose` 里是什么 |
| --- | --- | --- |
| [`Module` 模块](../middleend/module/ir_module.h) | `functions` | `choose` 是文件里的第二个函数定义 |
| [`Function` 函数](../middleend/module/ir_function.h) | `blocks` | 用 3 查到汇合块 B3 |
| [`Block` 基本块](../middleend/module/ir_block.h) | `insts` | 提升后的 B3 从 φ 开始，以 `ret` 结束 |
| [`Instruction` 指令](../middleend/module/ir_instruction.h) | `opcode` 和具体类的字段 | `PhiInst::res` 是 `%reg_11`，`RetInst::res` 是要返回的输入 |
| [`Operand` 操作数](../middleend/module/ir_operand.h) | `getType()` | `%reg_11` 是寄存器名，`2` 是常数，`%Block2` 是标签 |

### 只会 C，常见的 C++ 写法怎么读？

| 看到的写法 | 先读成这句话 |
| --- | --- |
| `ME::optimize`、`ME::Analysis::ControlFlowGraph` | `::` 指明名字在哪个范围内，`ME` 放中端代码，`Analysis` 放分析。 |
| `MemoryToRegisterPass().runOnFunction(*f)` | 创建一个只做内存提升的对象，调用它的方法处理 `f` 指向的函数。各种遍历共用的入口见 [`FunctionPass`](../interfaces/middleend/pass.h)。 |
| `for (Function* f : module.functions)` | 依次拿到指向各个函数对象的指针 `f`。`f->blocks` 就是 `(*f).blocks`。 |
| `runOnFunction(Function& f)` | `f` 是原对象的别名，修改它，后面的步骤就能看到。`const Function&` 表示经这个引用只读。 |
| `std::vector<T> pending` | 长度能变化的数组。`push_back` 放到末尾，`back` 看最后一项，`pop_back` 拿掉它。这样用就是后进先出的栈（stack）。 |
| `map`、`unordered_map` | 都是用键查值的表。前者按键排序，后者用散列值定位；`entry.first` 是键，`entry.second` 是值。 |
| `it = table.find(key)` | `it` 指向查到的表项；等于 `table.end()` 表示这次查找落空。`it->second` 取找到的值。 |
| `static_cast<LoadInst*>(inst)` | 已凭 `opcode` 确认是读取指令，换成具体类型的指针，就能访问 `ptr` 等专有字段。 |
| `forEachUse(inst, [&](Operand*& input) { ... })` | 对每一个数据输入执行花括号里的操作。`[&]` 允许使用外层变量；`Operand*&` 让 `input` 直接代表原指令里的指针位置。 |

最后一行尤其常用。打开 [`instruction_operands.h`](../middleend/pass/instruction_operands.h) 的指令表，
拿 `br i1 %reg_5, label %Block2, label %Block3` 试一下：`forEachUse` 访问条件一次，
`forEachTarget` 访问目标两次，`resultOf` 返回空指针。这条指令决定下一步去哪，自己的结果名是空的。

`Operand*` 和 `ptr` 也分属两层。前者是编译器用来指向“一个操作数的描述”的 C++ 指针；
后者是被编译程序里地址的类型。编译器用 `Operand*` 指向“整数常量 4”的描述时，生成的程序用的仍是数字 4。

再看 [`analysis_manager.h`](../middleend/pass/analysis/analysis_manager.h)。`get<ControlFlowGraph>(f)`
问管理器借 `f` 的图。只改加法输入可以继续用这张图；改掉跳转后 `invalidate(f)` 会一起清掉旧图和
依赖旧图的支配信息。下次问时再算。这样读 [`optimize.cpp`](../middleend/pass/optimize.cpp)
时，能看清相邻两步究竟共用了什么。

## 断点

想看到 `choose` 里两个 `load` 怎样一起改名，可以让调试器 GDB 停在编译器动笔替换前。
下面的 `debug` 配置是为了观察 **C++ 编译器自己**；给它的 `-O1` 是为了让它优化 **SysY 示例**。

```bash
cmake --preset debug
cmake --build --preset debug --target compiler
mkdir -p .temp/lab4
gdb -q --args .cache/build/debug/bin/compiler -llvm -O1 examples/lab4_basics.sy -o .temp/lab4/observed.ll
```

看到 `(gdb)` 提示符后，一行一行输入：

```gdb
break ME::MemoryToRegisterPass::runOnFunction
run
print function.funcDef->funcName.c_str()
continue
print function.funcDef->funcName.c_str()
tbreak ME::Replacements::apply
continue
print substitutes[7] == substitutes[10]
print ((ME::RegOperand*)substitutes[7])->regNum
disable
continue
quit
```

- `break` 设断点，`run` 启动编译器，`continue` 让它跑到下一处断点。前两次 `print` 分别找到
  `"straight"` 和 `"choose"`；查看名字时也可以直接 `print function.funcDef->funcName`。
- `tbreak` 是只停一次的临时断点。这次停在 `choose` 的替换表刚填完的位置。后两次 `print`
  应看到 **`true`** 和 **`11`**：两条读取共用一个替代结果，正是 B3 那条 φ 的 `%reg_11`。
  下标 7、10 来自这份示例的 `before.ll`，换了源程序先找两条 `load` 左边的编号。
- `disable` 关掉断点，`continue` 跑完余下的优化，`quit` 退出。打开 `observed.ll`，
  回到 `@choose` 的 `ret i32 %reg_11`，就能把内存里的表和最终文字对上。

## 带着一个问题继续读

- **一条跳转后面又写了 `ret 99`，哪条算数？** [手工搭建的 IR](../tests/optimizer_ir_test.cpp) 里的
  `checkSparseGraphAndEscapingAddress` 把这样的尾巴、不可达前驱和传给外部函数的地址放在一起。
- **怎么独立检查一棵支配树？** [`dominance_test.cpp`](../tests/dominance_test.cpp) 真正做了一遍
  “遮住一个点再找路”的实验，再和快速算法对照。
- **程序跑对了，怎么知道循环里的乘法真的换成了加法？** [`walkthrough`](../tests/lab4_test.py) 同时检查结果和
  IR 形状。运行 `python3 tests/lab4_test.py --suite properties`，打开 `test_output/optimization.ll`
  对照。若想看一份程序怎样分别交给两条编译路径，运行
  `python3 tests/lab4_differential.py --seed 9`，再读 [`compare`](../tests/lab4_differential.py)。
- **想核对某条规则的原始定义？** [LLVM 可变变量教程](https://llvm.org/docs/tutorial/MyFirstLanguageFrontend/LangImpl07.html)
  讲内存提升；[LLVM 指令手册](https://llvm.org/docs/LangRef.html#phi-instruction) 讲 φ 的来路；
  [GEP 说明](https://llvm.org/docs/GetElementPtr.html) 区分算地址和读内存；
  [循环术语图解](https://llvm.org/docs/LoopTerminology.html) 区分循环头、前置块和回边。
  本项目的算法取舍、论文出处与实验数据在 [Lab4 实现记录](ir-lab4.txt)。
