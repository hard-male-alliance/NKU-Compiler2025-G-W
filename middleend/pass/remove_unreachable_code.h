#ifndef SYSY_PASS_REMOVE_UNREACHABLE_CODE_H
#define SYSY_PASS_REMOVE_UNREACHABLE_CODE_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 可达性（reachability）问题：从函数入口出发，执行有机会走到哪一条指令？
    // 先处理块内的终结指令，再按控制流图移除整块，并同步修复合流点的取值。
    class RemoveUnreachableCodePass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
