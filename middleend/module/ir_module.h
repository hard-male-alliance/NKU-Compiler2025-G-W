#ifndef __MIDDLEEND_MODULE_IR_MODULE_H__
#define __MIDDLEEND_MODULE_IR_MODULE_H__

#include <middleend/module/ir_function.h>

namespace ME
{
    // Lab4 入口 ME::optimize 拿到的是这样一棵对象结构。读 examples/lab4_basics.sy 时可以逐层找：
    //   Module::functions      → straight、choose、knownBranch、main 这四份函数定义
    //   Function::blocks       → choose 中的 Block0、Block1、Block2、Block3
    //   Block::insts           → 同一块里按执行顺序排好的指令
    //   Instruction 的各字段   → 例如 load 读哪个地址、把读出的值起什么名字
    // 跳转可以把块连成环；上面列的是“谁装着谁”，执行先后要看各块末尾的跳转。
    // .ll 开头的 declare 如 @putint 只有声明，放在 funcDecls；实现由链接时的运行库提供。
    class Module : public Visitable
    {
      public:
        std::vector<GlbVarDeclInst*> globalVars;
        std::vector<FuncDeclInst*>   funcDecls;
        std::vector<Function*>       functions;

      public:
        Module();
        ~Module();

      public:
        virtual void accept(Visitor& visitor) override { visitor.visit(*this); }
    };
}  // namespace ME

#endif  // __MIDDLEEND_MODULE_IR_MODULE_H__
