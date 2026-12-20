#ifndef __MIDDLEEND_MODULE_IR_FUNCTION_H__
#define __MIDDLEEND_MODULE_IR_FUNCTION_H__

#include <middleend/module/ir_block.h>
#include <map>

namespace ME
{
    class Function : public Visitable
    {
      public:
        FuncDefInst*             funcDef;
        std::map<size_t, Block*> blocks;

      private:
        size_t maxLabel;
        size_t maxReg;

      public:
        // 框架保留的语法标签。一个函数可以有多个嵌套循环，优化器按真实跳转边和
        // 支配关系分别找出它们，见 middleend/pass/analysis/natural_loop.cpp。
        size_t loopStartLabel;
        size_t loopEndLabel;

      public:
        Function(FuncDefInst* definition);
        ~Function();

      public:
        virtual void accept(Visitor& visitor) override { visitor.visit(*this); }

        Block* createBlock();
        Block* getBlock(size_t label);
        void   setMaxReg(size_t registerNumber);
        size_t getMaxReg();
        void   setMaxLabel(size_t label);
        size_t getMaxLabel();
        size_t getNewRegId();
    };
}  // namespace ME

#endif  // __MIDDLEEND_MODULE_IR_FUNCTION_H__
