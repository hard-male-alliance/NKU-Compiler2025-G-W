#ifndef SYSY_PASS_MEMORY_TO_REGISTER_H
#define SYSY_PASS_MEMORY_TO_REGISTER_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 内存提升（memory to register，简称 mem2reg）：把“去这个地址读”改成“直接用这个值”。
    // 例如 int x = 4; x = x + 3; return x; 里的两次读，分别可以直接用 4 和加法结果。
    // 这里的“寄存器”只是中间代码中值的名字。值最终放在哪个机器寄存器或栈位置由后端决定。
    //
    // 输入：一个函数。optimize.cpp 已先清理不可达代码，剩下的跳转给出所有可能的来路。
    // 输出：原地改写能逐次追踪的局部标量（scalar，一次存一个数）。遇到多条来路，
    //       在块开头用 φ（phi）指令按来路选值。保留原来的基本块和跳转关系。
    // 第一次读 .cpp 时，从末尾的 runOnFunction 进入，再看 Renaming::run 如何分成两种情况。
    class MemoryToRegisterPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
