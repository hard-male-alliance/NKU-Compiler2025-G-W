#ifndef __BACKEND_MIR_M_FUNCTION_H__
#define __BACKEND_MIR_M_FUNCTION_H__

#include <backend/mir/m_block.h>
#include <backend/mir/m_frame_info.h>
#include <map>

namespace BE
{
    class Function
    {
      public:
        std::string                name;
        std::vector<Register>      params;
        std::vector<bool>          usedParams;
        std::map<uint32_t, Block*> blocks;

        int64_t                    stackSize       = 0;
        bool                       hasStackParam   = false;
        bool                       hasDynamicStack = false;
        int                        paramSize       = 0;
        std::vector<MInstruction*> allocInsts;
        MFrameInfo                 frameInfo;

      public:
        bool paramUsed(size_t i) const { return usedParams.empty() || usedParams[i]; }

        Function(const std::string& name)
            : name(name), params(), blocks(), stackSize(0), hasStackParam(false), paramSize(0), frameInfo()
        {}
        ~Function()
        {
            for (auto& [id, block] : blocks)
            {
                delete block;
                block = nullptr;
            }
            blocks.clear();
        }
    };
}  // namespace BE

#endif  // __BACKEND_MIR_M_FUNCTION_H__
