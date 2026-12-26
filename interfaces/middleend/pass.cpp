#include <middleend/pass.h>
#include <middleend/module/ir_module.h>
#include <middleend/module/ir_function.h>

namespace ME
{
    void FunctionPass::runOnModule(Module& module)
    {
        // 这里是“一个步骤处理所有函数”。Lab4 的 optimize 还会反过来：
        // 先让一个函数做完前几步，共用它的分析结果，再换下一个函数。
        for (Function* function : module.functions) runOnFunction(*function);
    }
}  // namespace ME
