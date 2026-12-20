#ifndef __INTERFACES_MIDDLEEND_PASS_H__
#define __INTERFACES_MIDDLEEND_PASS_H__

namespace ME
{
    class Module;
    class Function;
}  // namespace ME

namespace ME
{
    // 一次优化遍历（pass）接收一份中间代码，直接修改其中的指令或控制流。
    // 模块（module）包含整个源文件，函数（function）是其中一个可单独处理的单元。
    class Pass
    {
      public:
        virtual ~Pass()                                = default;
        virtual void runOnModule(Module& module)       = 0;
        virtual void runOnFunction(Function& function) = 0;
    };

    // 需要协调多个函数的遍历自己定义模块入口。
    class ModulePass : public Pass
    {
      public:
        virtual void runOnModule(Module& module) override       = 0;
        virtual void runOnFunction(Function& function) override = 0;
    };

    // 每个函数可以独立改写时，只需实现 runOnFunction。
    // 例如公共子表达式表在一个函数结束时就清空，下一个函数拥有自己的寄存器。
    class FunctionPass : public Pass
    {
      public:
        virtual void runOnModule(Module& module) override;
        virtual void runOnFunction(Function& function) override = 0;
    };
}  // namespace ME

#endif  // __INTERFACES_MIDDLEEND_PASS_H__
