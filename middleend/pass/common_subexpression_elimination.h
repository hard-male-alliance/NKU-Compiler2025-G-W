#ifndef SYSY_PASS_COMMON_SUBEXPRESSION_ELIMINATION_H
#define SYSY_PASS_COMMON_SUBEXPRESSION_ELIMINATION_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 标量公共子表达式删除（Common Subexpression Elimination，CSE）。
    // 标量指一个整数、浮点数、地址等单个值。例如 (a*b) + (b*a) 中有两次乘法，
    // 若 a、b 是同一对整数，就可以只算一次 p = a*b，再算 p+p。
    // 跨基本块还要问：“每次用到 p 之前都算过 p 吗？” 见 .cpp 的 sharedProduct。
    // 本遍历复用已有的结果，所有分支上的计算都留在原处或被替换，跳转路径保持原样。
    class CommonSubexpressionEliminationPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
