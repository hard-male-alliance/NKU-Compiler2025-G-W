#ifndef __INTERFACES_MIDDLEEND_PASS_H__
#define __INTERFACES_MIDDLEEND_PASS_H__

namespace ME
{
    class Module;
    class Function;
}  // namespace ME

namespace ME
{
    // 把一次优化遍历（pass）理解成一次有明确目标的改稿，例如“只划掉走不到的代码”。
    // 一次遍历内部可以反复查找：删掉一条路后，可能又发现下一个路口只剩一个方向。
    // 与它配合的分析（analysis）提供事实，例如“从入口能走到哪些块”。调度顺序见
    // middleend/pass/optimize.cpp，分析结果的复用见 middleend/pass/analysis/analysis_manager.h。
    //
    // Module 是整个源文件的中间表示，Function 是其中一个函数。参数里的 & 表示引用：
    // 各步接力修改同一份对象，下一步直接看到上一步的结果。这里的 = 0 是纯虚函数
    // （pure virtual function）声明：基类约定接口，具体做法由派生类提供。
    class Pass
    {
      public:
        virtual ~Pass()                                = default;
        virtual void runOnModule(Module& module)       = 0;
        virtual void runOnFunction(Function& function) = 0;
    };

    // 需要协调多个函数的遍历可自己定义模块入口。Lab4 的跨函数读写分析采用另一种组合：
    // 在 optimize 里显式创建一次 MemoryEffects，交给处理各个函数的外提遍历共享。
    class ModulePass : public Pass
    {
      public:
        virtual void runOnModule(Module& module) override       = 0;
        virtual void runOnFunction(Function& function) override = 0;
    };

    // 每个函数可以独立改写时，只需实现 runOnFunction。举例读下面的函数名：
    //   MemoryToRegisterPass().runOnFunction(*function);
    // 圆括号构造一个临时遍历对象；*function 取出指针指向的函数，交给它改写。
    // 想对每个函数做同一件事，还可以用 pass.cpp 提供的 runOnModule 循环。
    class FunctionPass : public Pass
    {
      public:
        virtual void runOnModule(Module& module) override;
        virtual void runOnFunction(Function& function) override = 0;
    };
}  // namespace ME

#endif  // __INTERFACES_MIDDLEEND_PASS_H__
