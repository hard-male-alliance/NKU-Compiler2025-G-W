#ifndef SYSY_NATURAL_LOOP_H
#define SYSY_NATURAL_LOOP_H

#include <middleend/module/ir_function.h>
#include <vector>

namespace ME::Analysis
{
    // 中间代码里 for 和 while 都已变成跳转。怎样从箭头认出一轮从哪里开始、到哪里结束？
    // 看 examples/optimization.sy 的 progression（-llvm -O1），把 Block2 简写成 2：
    //
    //   0 → 1 → 2 ──真──→ 3 → 4
    //           ↑             │
    //           └─────────────┘
    //   另有一条 2 ──假──→ 5（返回 sum）。
    //
    // 自然循环（natural loop）的所有外部来路都先到同一个块，叫循环头（header）。
    // 这里 1 → 2 带来初值，4 → 2 带来更新值；头部的合流指令（φ，phi）按这两个前驱标签选值。
    // “同一个头”允许多个块分别跳到它。比如 while 里的 continue 可能另开一条回边。
    // 术语对照：https://llvm.org/docs/LoopTerminology.html
    struct NaturalLoop
    {
        Block*              header;   // 2：本例在这里判断 index < limit。
        std::vector<Block*> entries;  // [1]：入口前驱，位于循环外，直接跳到头。
        std::vector<Block*> latches;  // [4]：回边起点（latch），从循环内直接跳回头。
        std::vector<Block*> members;  // [2,3,4]：成员块，包含头；若有内层循环，也包含它的成员。
    };

    // 循环列表按内层在前、外层在后排列。强度削弱顺着读，循环不变量外提反着读。
    // Block* 借自函数；改写跳转后要让旧图失效，再为下一轮优化重新找循环。
    std::vector<NaturalLoop> findNaturalLoops(Function& function);
}  // namespace ME::Analysis

#endif
