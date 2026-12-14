#ifndef SYSY_PASS_REASSOCIATE_H
#define SYSY_PASS_REASSOCIATE_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class ReassociatePass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
