#ifndef SYSY_NATURAL_LOOP_H
#define SYSY_NATURAL_LOOP_H

#include <middleend/module/ir_function.h>
#include <vector>

namespace ME::Analysis
{
    // 自然循环（natural loop）只有一个入口位置，但可以有多条进入和返回的边。
    //                           ┌── continue ──┐
    //   循环外的块 ──→ 循环头 ──→ 循环体         ↓
    //                   ↑       └── 正常更新 ──┤
    //                   └─────────────────────┘
    // entries、latches 存的是这些边的起点；所有边的终点都是 header。
    struct NaturalLoop
    {
        Block*              header;
        std::vector<Block*> entries;
        std::vector<Block*> latches;
        std::vector<Block*> members;  // 包含循环头和嵌套循环，普通定义排在使用之前。
    };

    // 返回从内到外排列的循环。只借用块指针；一旦改变跳转，下一轮分析要重新发现循环。
    std::vector<NaturalLoop> findNaturalLoops(Function& function);
}  // namespace ME::Analysis

#endif
