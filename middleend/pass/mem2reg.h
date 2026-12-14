#ifndef SYSY_PASS_MEM2REG_H
#define SYSY_PASS_MEM2REG_H

#include <interfaces/middleend/pass.h>

namespace ME
{
    class Mem2RegPass : public FunctionPass
    {
      public:
        void runOnFunction(Function& function) override;
    };
}  // namespace ME

#endif
