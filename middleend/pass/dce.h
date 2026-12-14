#ifndef SYSY_PASS_DCE_H
#define SYSY_PASS_DCE_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class DeadCodePass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
