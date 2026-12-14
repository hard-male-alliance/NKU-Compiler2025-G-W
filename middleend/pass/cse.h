#ifndef SYSY_MIDDLEEND_PASS_CSE_H
#define SYSY_MIDDLEEND_PASS_CSE_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class CSEPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
