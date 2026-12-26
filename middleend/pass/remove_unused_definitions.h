#ifndef SYSY_PASS_REMOVE_UNUSED_DEFINITIONS_H
#define SYSY_PASS_REMOVE_UNUSED_DEFINITIONS_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    // 同样是 int t = ...; 之后再也没读过 t，右边是 x + 3 就能删掉加法，
    // 是 getint() 就得留下读入操作。除了产生返回值，还改变外界的行为叫副作用
    // （side effect）。只有“结果无人使用”和“指令本身可删”同时成立，才动手删除。
    // 实现里从最后一个无人读取的结果往前追溯；跳转保持原样，支配关系也仍然有效。
    class RemoveUnusedDefinitionsPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
