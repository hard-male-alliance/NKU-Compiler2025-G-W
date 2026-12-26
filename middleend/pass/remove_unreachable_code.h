#ifndef SYSY_PASS_REMOVE_UNREACHABLE_CODE_H
#define SYSY_PASS_REMOVE_UNREACHABLE_CODE_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 可达性（reachability）问题：从函数入口出发，沿可能的跳转，能走到哪里？
    // if (0) putint(7); 的输出可以删，因为这条路走不通。换成 if (getint())，
    // 输入要到运行时才知道，分析就沿两个方向都走。这里判断的是“有没有路”；
    // 对于走得到、却白算了的乘法，另看 remove_unused_definitions.cpp。
    //
    // 先清理块内跳转或返回之后的指令，再凭控制流图（control flow graph，CFG）
    // 删除整块。每删一条来路，合流点按来路选值的 φ（phi）指令也得同步更新。
    class RemoveUnreachableCodePass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
