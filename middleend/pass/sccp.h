#ifndef SYSY_MIDDLEEND_PASS_SCCP_H
#define SYSY_MIDDLEEND_PASS_SCCP_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class SCCPPass final : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
