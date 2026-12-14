#ifndef SYSY_MIDDLEEND_PASS_INLINE_H
#define SYSY_MIDDLEEND_PASS_INLINE_H

#include <interfaces/middleend/pass.h>
#include <cstddef>
#include <string>
#include <unordered_map>

namespace ME
{
    class InlinePass final : public ModulePass
    {
      public:
        void runOnModule(Module& module) override;
        void runOnFunction(Function& function) override;

      private:
        struct Target
        {
            Function* function;
            size_t    cost;
        };
        std::unordered_map<std::string, Target> targets;

        size_t inlineCost(const Function& function) const;
    };
}  // namespace ME

#endif
