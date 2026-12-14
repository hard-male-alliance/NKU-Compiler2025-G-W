#ifndef SYSY_MIDDLEEND_PASS_LICM_H
#define SYSY_MIDDLEEND_PASS_LICM_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class LICMPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
