#include <middleend/module/ir_function.h>
#include <middleend/pass/analysis/analysis_manager.h>

namespace ME
{
    Function::Function(FuncDefInst* definition)
        : funcDef(definition), blocks(), maxLabel(0), maxReg(0), loopStartLabel(0), loopEndLabel(0)
    {}
    Function::~Function()
    {
        // 分析缓存借用函数地址作为键。先清理这一行，再释放函数拥有的定义和基本块。
        Analysis::analysisManager.invalidate(*this);
        delete funcDef;
        for (const std::pair<const size_t, Block*>& block : blocks) delete block.second;
    }

    Block* Function::createBlock()
    {
        Block* newBlock  = new Block(maxLabel);
        blocks[maxLabel] = newBlock;

        maxLabel++;
        return newBlock;
    }
    Block* Function::getBlock(size_t label)
    {
        const std::map<size_t, Block*>::const_iterator found = blocks.find(label);
        return found == blocks.end() ? nullptr : found->second;
    }
    void   Function::setMaxReg(size_t registerNumber) { maxReg = registerNumber; }
    size_t Function::getMaxReg() { return maxReg; }
    void   Function::setMaxLabel(size_t label) { maxLabel = label; }
    size_t Function::getMaxLabel() { return maxLabel; }
    size_t Function::getNewRegId() { return ++maxReg; }
}  // namespace ME
