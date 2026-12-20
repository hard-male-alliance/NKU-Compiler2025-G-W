#ifndef SYSY_LOOP_INVARIANT_CODE_MOTION_H
#define SYSY_LOOP_INVARIANT_CODE_MOTION_H

#include <interfaces/middleend/pass.h>
#include <middleend/pass/analysis/memory_effects.h>

namespace ME
{
    // 循环不变量外提（Loop Invariant Code Motion）：把原本每轮都做的相同访存或
    // 函数调用，改为进入循环时只做一次。内存与调用关系从整个模块中得到。
    class LoopInvariantCodeMotionPass final : public FunctionPass
    {
        const Analysis::MemoryEffects& memoryEffects;

      public:
        explicit LoopInvariantCodeMotionPass(const Analysis::MemoryEffects& effects) : memoryEffects(effects) {}
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
