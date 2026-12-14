#ifndef __MIDDLEEND_PASS_UNIFY_RETURN_H__
#define __MIDDLEEND_PASS_UNIFY_RETURN_H__

#include <interfaces/middleend/pass.h>

namespace ME
{
    class UnifyReturnPass : public ModulePass
    {
      public:
        void runOnModule(Module& module) override;
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif  // __MIDDLEEND_PASS_UNIFY_RETURN_H__
