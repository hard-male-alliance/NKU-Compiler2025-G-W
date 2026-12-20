#ifndef SYSY_PASS_COMMON_SUBEXPRESSION_ELIMINATION_H
#define SYSY_PASS_COMMON_SUBEXPRESSION_ELIMINATION_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 标量公共子表达式删除（Common Subexpression Elimination）：
    // 当同一条早先的计算位于到达当前位置的每一条路径上时，直接使用它的结果。
    class CommonSubexpressionEliminationPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
