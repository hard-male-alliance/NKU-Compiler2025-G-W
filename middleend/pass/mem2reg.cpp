#include <middleend/pass/mem2reg.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>
#include <unordered_map>

namespace ME
{
    namespace
    {
        struct Slot
        {
            DataType            type;
            Operand*            value;
            std::vector<size_t> defs;
            std::vector<size_t> reads;

            // A read before the first store has unspecified value in SysY.
            explicit Slot(DataType type)
                : type(type),
                  value(type == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0)) : getImmeI32Operand(0))
            {}

            void record(size_t id, bool store)
            {
                if (!defs.empty() && defs.back() == id) return;
                if (store)
                    defs.push_back(id);
                else if (reads.empty() || reads.back() != id)
                    reads.push_back(id);
            }
        };

        using Slots = std::unordered_map<Operand*, Slot>;

        void inspect(Slots& slots, Instruction* inst, size_t id)
        {
            Operand* ptr;
            DataType type;
            if (inst->opcode == Operator::LOAD)
            {
                auto* load = static_cast<LoadInst*>(inst);
                ptr        = load->ptr;
                type       = load->dt;
            }
            else if (inst->opcode == Operator::STORE)
            {
                auto* store = static_cast<StoreInst*>(inst);
                slots.erase(store->val);
                ptr  = store->ptr;
                type = store->dt;
            }
            else
            {
                forEachUse(inst, [&](Operand* use) { slots.erase(use); });
                return;
            }
            auto it = slots.find(ptr);
            if (it == slots.end()) return;
            if (it->second.type != type)
                slots.erase(it);
            else
                it->second.record(id, inst->opcode == Operator::STORE);
        }

        // Tag scratch entries by slot so sparse liveness costs only the blocks
        // reached from reads, not a cleared whole-function bitmap per variable.
        struct Marks
        {
            Slot* def  = nullptr;
            Slot* live = nullptr;
            Slot* phi  = nullptr;
        };

        class Promotion
        {
            Function&                function;
            Slots&                   slots;
            const Analysis::CFG&     cfg;
            const Analysis::DomInfo& dom;
            Replacements             replacements;

            using Phi = std::pair<Slot*, PhiInst*>;
            std::vector<std::vector<Phi>>           phis;
            std::vector<Marks>                      marks;
            std::vector<std::pair<Slot*, Operand*>> undo;

            void markLive(Slot& slot)
            {
                for (auto id : slot.defs) marks[id].def = &slot;
                for (auto id : slot.reads) marks[id].live = &slot;
                auto live = std::move(slot.reads);
                while (!live.empty())
                {
                    size_t id = live.back();
                    live.pop_back();
                    for (auto pred : cfg.invG_id[id])
                    {
                        auto& m = marks[pred];
                        if (m.def == &slot || m.live == &slot) continue;
                        m.live = &slot;
                        live.push_back(pred);
                    }
                }
            }

            void place(Slot& slot)
            {
                if (slot.reads.empty()) return;
                // In particular, thousands of entry-defined values spanning the
                // same long region should never walk that region for liveness.
                const auto& frontier = dom.getDomFrontier();
                auto        canMerge = [&](size_t id) { return !frontier[id].empty(); };
                if (std::none_of(slot.defs.begin(), slot.defs.end(), canMerge)) return;
                markLive(slot);

                // A PHI is itself a definition, extending the frontier until closed.
                while (!slot.defs.empty())
                {
                    size_t id = slot.defs.back();
                    slot.defs.pop_back();
                    for (int join : frontier[id])
                    {
                        auto& m = marks[join];
                        if (m.live != &slot || m.phi == &slot) continue;
                        m.phi     = &slot;
                        auto* reg = getRegOperand(function.getNewRegId());
                        phis[join].emplace_back(&slot, new PhiInst(slot.type, reg));
                        if (m.def != &slot) slot.defs.push_back(join);
                    }
                }
            }

            void bind(Slot& slot, Operand* value)
            {
                undo.emplace_back(&slot, slot.value);
                slot.value = value;
            }

            bool promote(Instruction* inst)
            {
                if (inst->opcode == Operator::ALLOCA) return slots.count(static_cast<AllocaInst*>(inst)->res);
                if (inst->opcode == Operator::LOAD)
                {
                    auto* load = static_cast<LoadInst*>(inst);
                    auto  it   = slots.find(load->ptr);
                    if (it == slots.end()) return false;
                    replacements.add(load->res, it->second.value);
                    return true;
                }
                if (inst->opcode != Operator::STORE) return false;
                auto* store = static_cast<StoreInst*>(inst);
                auto  it    = slots.find(store->ptr);
                if (it == slots.end()) return false;
                bind(it->second, store->val);
                return true;
            }

            void rename(Block& block)
            {
                auto id = block.blockId;
                for (auto [slot, phi] : phis[id])
                {
                    bind(*slot, phi->res);
                    block.insertFront(phi);
                }
                auto& insts = block.insts;
                auto  out   = insts.begin();
                for (auto* inst : insts)
                {
                    if (promote(inst))
                        delete inst;
                    else
                        *out++ = inst;
                }
                insts.erase(out, insts.end());

                for (auto next : cfg.G_id[id])
                    for (auto [slot, phi] : phis[next]) phi->addIncoming(slot->value, getLabelOperand(id));
            }

          public:
            Promotion(Function& f, Slots& slots)
                : function(f),
                  slots(slots),
                  cfg(*Analysis::AM.get<Analysis::CFG>(f)),
                  dom(*Analysis::AM.get<Analysis::DomInfo>(f)),
                  phis(cfg.G_id.size()),
                  marks(cfg.G_id.size())
            {}

            void run(Block& entry)
            {
                // Follow declaration order rather than the addresses of interned operands.
                for (auto* inst : entry.insts)
                {
                    if (inst->opcode != Operator::ALLOCA) continue;
                    auto it = slots.find(static_cast<AllocaInst*>(inst)->res);
                    if (it != slots.end()) place(it->second);
                }

                // Each pending subtree inherits its parent's final bindings.
                std::vector<std::pair<size_t, size_t>> work;
                for (auto& [id, block] : function.blocks)
                    if (dom.getImmDom()[id] == -1) work.emplace_back(id, 0);
                while (!work.empty())
                {
                    auto [id, checkpoint] = work.back();
                    work.pop_back();
                    while (undo.size() > checkpoint)
                    {
                        auto [slot, value] = undo.back();
                        slot->value        = value;
                        undo.pop_back();
                    }
                    rename(*function.blocks.at(id));
                    for (int child : dom.getDomTree()[id]) work.emplace_back(child, undo.size());
                }
                // Existing PHIs may reference loads in backedge predecessors visited later.
                replacements.apply(function);
            }
        };
    }  // namespace

    void Mem2RegPass::runOnFunction(Function& function)
    {
        auto* entry = function.getBlock(0);
        if (!entry) return;
        Slots slots;
        for (auto* inst : entry->insts)
        {
            if (inst->opcode != Operator::ALLOCA) continue;
            auto* alloc = static_cast<AllocaInst*>(inst);
            if (!alloc->dims.empty() || alloc->elementCount) continue;
            auto dt = alloc->dt;
            if (dt == DataType::I32 || dt == DataType::F32 || dt == DataType::I1 || dt == DataType::I8 ||
                dt == DataType::I64)
                slots.try_emplace(alloc->res, dt);
        }
        if (slots.empty()) return;
        for (auto& [id, block] : function.blocks)
            for (auto* inst : block->insts) inspect(slots, inst, id);
        if (!slots.empty()) Promotion(function, slots).run(*entry);
    }
}  // namespace ME
