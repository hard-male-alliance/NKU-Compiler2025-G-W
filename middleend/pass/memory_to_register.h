#ifndef SYSY_PASS_MEMORY_TO_REGISTER_H
#define SYSY_PASS_MEMORY_TO_REGISTER_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 内存提升（memory to register）：用“这里的变量值是谁”替代对局部变量地址的反复读写。
    // 寄存器是中间代码中值的名字。由后端再决定每个值存放在哪个机器寄存器或栈位置。
    class MemoryToRegisterPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
