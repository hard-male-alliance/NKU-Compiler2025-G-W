#ifndef __MIDDLEEND_MODULE_IR_FUNCTION_H__
#define __MIDDLEEND_MODULE_IR_FUNCTION_H__

#include <middleend/module/ir_block.h>
#include <map>

namespace ME
{
    class Function : public Visitable
    {
      public:
        // funcDef 记录函数名、返回类型和参数。blocks 按“块号 → 块对象”存放函数体。
        // 读 for (const std::pair<const size_t, Block*>& item : function.blocks) 时，
        // item.first 是块号，item.second 指向对应的块。块号是名字，删除块时其余名字仍然有效。
        // 例如 knownBranch 优化后从 Block2 跳到 Block4，blocks 里依次只有 0、1、2、4。
        FuncDefInst*             funcDef;
        std::map<size_t, Block*> blocks;

      private:
        // 两套编号彼此独立。createBlock 先用 maxLabel 再加一，首块是 Block0；
        // getNewRegId 先加一再返回，首个新名字是 %reg_1。删掉旧指令会留下编号空隙，
        // 所以 getMaxReg() + 1 适合当“按寄存器号查表”的容量，和现存指令条数含义不同。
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
