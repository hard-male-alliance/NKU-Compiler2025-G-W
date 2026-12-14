#ifndef SYSY_PASS_SIMPLIFY_CFG_H
#define SYSY_PASS_SIMPLIFY_CFG_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class SimplifyCFGPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
