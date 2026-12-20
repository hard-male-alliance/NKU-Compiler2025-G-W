#ifndef SYSY_PASS_REMOVE_UNUSED_DEFINITIONS_H
#define SYSY_PASS_REMOVE_UNUSED_DEFINITIONS_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 删除结果无人读取且没有副作用的指令。保留控制流，因而已有的支配关系仍然有效。
    class RemoveUnusedDefinitionsPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
