#ifndef SYSY_INDUCTION_VARIABLE_STRENGTH_REDUCTION_H
#define SYSY_INDUCTION_VARIABLE_STRENGTH_REDUCTION_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 循环归纳变量强度削弱（induction variable strength reduction）：
    // 已知行号每轮增加 1，便可让行首下标每轮增加列数，省掉反复计算“行号 × 列数”。
    class InductionVariableStrengthReductionPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
