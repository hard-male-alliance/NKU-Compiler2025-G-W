#ifndef SYSY_BACKEND_INCOMING_ARGUMENTS_H
#define SYSY_BACKEND_INCOMING_ARGUMENTS_H

#include <backend/isel/calling_convention.h>
#include <backend/mir/m_function.h>
#include <backend/target/target_instr_adapter.h>
#include <map>
#include <utility>

namespace BE
{
    // Register arguments must be captured before the body can clobber them.
    // Stack arguments live in the caller's frame: load them on first use in
    // the entry block instead of spilling a wide signature straight back out.
    template <class MakeMove, class MakeLoad>
    void lowerIncoming(
        Function& func, ABI abi, const Targeting::TargetInstrAdapter& adapter, MakeMove moveReg, MakeLoad incomingLoad)
    {
        if (func.params.empty() || func.blocks.empty()) return;
        ArgCursor                                    args(abi);
        std::vector<MInstruction*>                   prefix;
        std::map<uint32_t, std::pair<Register, int>> pending;
        for (size_t i = 0; i < func.params.size(); ++i)
        {
            Register dst = func.params[i];
            auto     loc = args.next(dst.dt);
            if (!func.paramUsed(i)) continue;
            if (loc.onStack())
                pending.emplace(dst.rId, std::make_pair(dst, loc.offset));
            else
                prefix.push_back(moveReg(dst, loc.reg));
        }
        func.hasStackParam = args.bytes != 0;

        auto&                 entry = func.blocks.begin()->second->insts;
        std::vector<Register> uses;
        while (!pending.empty() && !entry.empty())
        {
            auto* inst = entry.front();
            if (adapter.isCondBranch(inst) || adapter.isUncondBranch(inst) || adapter.isReturn(inst)) break;
            uses.clear();
            adapter.enumUses(inst, uses);
            for (Register use : uses)
            {
                if (!use.isVreg) continue;
                auto it = pending.find(use.rId);
                if (it == pending.end()) continue;
                auto [dst, offset] = it->second;
                prefix.push_back(incomingLoad(dst, offset));
                pending.erase(it);
            }
            prefix.push_back(inst);
            entry.pop_front();
        }
        // The remaining definitions must dominate every successor.
        for (auto& [id, arg] : pending) prefix.push_back(incomingLoad(arg.first, arg.second));
        entry.insert(entry.begin(), prefix.begin(), prefix.end());
    }
}  // namespace BE

#endif
