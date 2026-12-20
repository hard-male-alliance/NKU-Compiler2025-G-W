#include <backend/isel/direct_isel.h>
#include <middleend/pass/instruction_operands.h>

namespace BE
{
    static uint64_t edgeId(uint32_t from, uint32_t to) { return (uint64_t(from) << 32) | to; }

    void DirectISel::addPhi(uint32_t to, ME::PhiInst& inst)
    {
        Register dest = reg(inst.res, inst.dt);
        for (auto [label, src] : inst.incomingVals)
        {
            if (src == inst.res) continue;
            edges[edgeId(ME::labelNumber(label), to)].push_back({dest, src});
        }
    }

    void DirectISel::parallelCopy(const std::vector<Transfer>& transfers)
    {
        if (transfers.size() == 1) return assign(transfers.front().dest, transfers.front().src);

        struct Move
        {
            Register     dst, src;
            ME::Operand* literal = nullptr;
            size_t       readers = 0;
        };
        std::vector<Move>                    moves;
        std::unordered_map<uint32_t, size_t> writes;
        moves.reserve(transfers.size());
        // Resolve address expressions against the old state. Literals can
        // instead be written directly into their final destination.
        for (auto [dst, op] : transfers)
        {
            writes.emplace(dst.rId, moves.size());
            if (op->getType() == ME::OperandType::IMMEI32 || op->getType() == ME::OperandType::IMMEF32)
                moves.push_back({dst, Register(), op});
            else
                moves.push_back({dst, value(op, dst.dt)});
        }

        auto writer = [&](Register src) -> Move* {
            if (!src.isVreg) return nullptr;
            auto it = writes.find(src.rId);
            return it == writes.end() ? nullptr : &moves[it->second];
        };
        for (auto& m : moves)
            if (auto* source = writer(m.src)) ++source->readers;

        // Overwrite a destination only when its old value is dead. Removing
        // leaves this way also handles an old value feeding several PHIs.
        std::vector<Move*> ready;
        for (auto& m : moves)
            if (!m.readers) ready.push_back(&m);
        while (!ready.empty())
        {
            auto& m = *ready.back();
            ready.pop_back();
            if (m.literal)
                assign(m.dst, m.literal);
            else
                copy(m.dst, m.src);
            auto* source = writer(m.src);
            if (source && !--source->readers) ready.push_back(source);
        }

        // The remaining graph is a disjoint union of cycles. Saving one
        // value cuts each cycle, including swaps on a loop backedge.
        for (auto& first : moves)
        {
            if (!first.readers) continue;
            auto saved = getVReg(first.dst.dt);
            copy(saved, first.dst);
            auto* m = &first;
            do {
                auto* next = writer(m->src);
                copy(m->dst, next == &first ? saved : m->src);
                m->readers = 0;
                m          = next;
            } while (m != &first);
        }
    }

    uint32_t DirectISel::edge(uint32_t to, bool split)
    {
        const auto it = edges.find(edgeId(block->blockId, to));
        if (it == edges.end()) return to;
        if (!split)
        {
            parallelCopy(it->second);
            return to;
        }

        auto* from  = block;
        auto  saved = std::move(globals);
        globals.clear();
        const uint32_t id = func->blocks.rbegin()->first + 1;
        block             = new Block(id);
        func->blocks.emplace(id, block);
        parallelCopy(it->second);
        jump(to);
        globals = std::move(saved);
        block   = from;
        return id;
    }

    void DirectISel::visit(ME::BrCondInst& inst)
    {
        const size_t yes = ME::labelNumber(inst.trueTar);
        const size_t no  = ME::labelNumber(inst.falseTar);
        if (yes == no) return jump(edge(yes, false));
        if (inst.cond->getType() == ME::OperandType::IMMEI32)
            return jump(edge(static_cast<ME::ImmeI32Operand*>(inst.cond)->value ? yes : no, false));
        auto trueEdge  = edge(yes, true);
        auto falseEdge = edge(no, true);
        branch(inst.cond, fused, trueEdge, falseEdge);
    }

    void DirectISel::visit(ME::BrUncondInst& inst) { jump(edge(ME::labelNumber(inst.target), false)); }
}  // namespace BE
