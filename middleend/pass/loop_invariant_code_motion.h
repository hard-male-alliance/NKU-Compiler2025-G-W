#ifndef SYSY_LOOP_INVARIANT_CODE_MOTION_H
#define SYSY_LOOP_INVARIANT_CODE_MOTION_H

#include <interfaces/middleend/pass.h>
#include <middleend/pass/analysis/memory_effects.h>

namespace ME
{
    // 循环不变量外提（Loop Invariant Code Motion，LICM）：把原本每轮都做的相同访存或
    // 函数调用，改为进入循环时只做一次。这里的“不变”指各轮相同，值可以等运行时才知道。
    // 例如 examples/optimization.sy 中 main 用 getint() 读入 position，stableMemory 每轮都用这个下标。
    //
    // optimize.cpp 先用整个模块生成一份 MemoryEffects，再让每个函数借用它查调用和读写关系。
    // 改写时以一层自然循环为单位：一个量在内层循环里固定，在外层循环里却可能每轮都变。
    class LoopInvariantCodeMotionPass final : public FunctionPass
    {
        const Analysis::MemoryEffects& memoryEffects;

      public:
        explicit LoopInvariantCodeMotionPass(const Analysis::MemoryEffects& effects) : memoryEffects(effects) {}
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
