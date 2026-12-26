#ifndef SYSY_PASS_OPTIMIZE_H
#define SYSY_PASS_OPTIMIZE_H

namespace ME
{
    class Module;

    // Lab4 的入口。Lab3 已把源程序翻译成一组函数和指令，module 就是这份中间表示
    // （intermediate representation，IR）。level 为 0 时原样保留，其余受支持的档位
    // 在同一个 module 上做改写。-llvm 和 -S 在此之后才分流，见 main.cpp。
    void optimize(Module& module, int level);
}  // namespace ME

#endif
