#ifndef SYSY_INDUCTION_VARIABLE_STRENGTH_REDUCTION_H
#define SYSY_INDUCTION_VARIABLE_STRENGTH_REDUCTION_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 循环归纳变量强度削弱（induction variable strength reduction）
    // 把二维数组按行铺平，每行占 5 格。行号 i 依次是 0、1、2，行首下标就是 0、5、10。
    // i 是基本归纳变量，5 * i 是由它派生的归纳变量。只要每次换行时给下标加 5，
    // 就能省掉每一轮的乘法。这就是这里的“削弱”：用加法递推同一个值。
    //
    // 输入：适合提升的局部标量已改成直接传值，能从循环头的合流指令（φ，phi）看出初值和更新。
    // 输出：给选中的整数算式新建 φ 和更新指令，沿用原来的跳转，保留原来的循环判断。
    // 在 .cpp 中先读开头算例，再从文件末尾 runOnFunction → LoopReduction::run 往里读。
    class InductionVariableStrengthReductionPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
