#include <middleend/pass/licm.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace ME
{
    namespace
    {
        using Values = std::unordered_set<Operand*>;

        struct Loop
        {
            Block*                     header;
            std::vector<Block*>        entries;
            std::unordered_set<Block*> members;
        };

        // All latches pointing to the same header belong to one natural loop.
        Loop findLoop(Block* header, const Analysis::CFG& cfg, const Analysis::DomInfo& dom)
        {
            Loop                loop{header, {}, {header}};
            std::vector<Block*> pending;
            for (auto* pred : cfg.invG[header->blockId])
            {
                if (dom.dominates(header->blockId, pred->blockId))
                    pending.push_back(pred);
                else
                    loop.entries.push_back(pred);
            }
            while (!pending.empty())
            {
                auto* block = pending.back();
                pending.pop_back();
                if (!loop.members.insert(block).second) continue;
                for (auto* pred : cfg.invG[block->blockId]) pending.push_back(pred);
            }
            return loop;
        }

        Block* preheader(Function& function, const Loop& loop)
        {
            auto* first = loop.entries.front();
            if (loop.entries.size() == 1 && first->insts.back()->opcode == Operator::BR_UNCOND) return first;

            auto* before      = function.createBlock();
            auto* label       = getLabelOperand(before->blockId);
            auto* headerLabel = getLabelOperand(loop.header->blockId);
            for (auto* pred : loop.entries)
                forEachTarget(pred->insts.back(), [&](Operand*& target) {
                    if (target == headerLabel) target = label;
                });

            // Merge just the entry edges; backedge values stay on the original PHIs.
            for (auto* inst : loop.header->insts)
            {
                if (inst->opcode != Operator::PHI) break;
                auto*    phi     = static_cast<PhiInst*>(inst);
                Operand* initial = nullptr;
                PhiInst* merge   = nullptr;
                if (loop.entries.size() > 1)
                {
                    merge = new PhiInst(phi->dt, getRegOperand(function.getNewRegId()));
                    before->insertBack(merge);
                }
                for (auto* pred : loop.entries)
                {
                    auto* incoming = getLabelOperand(pred->blockId);
                    initial        = phi->incomingVals.at(incoming);
                    phi->incomingVals.erase(incoming);
                    if (merge) merge->addIncoming(initial, incoming);
                }
                phi->addIncoming(merge ? merge->res : initial, label);
            }
            before->insertBack(new BrUncondInst(headerLabel));
            return before;
        }

        bool canSpeculate(Instruction* inst)
        {
            if (inst->opcode != Operator::DIV && inst->opcode != Operator::MOD) return true;
            auto* rhs = static_cast<ArithmeticInst*>(inst)->rhs;
            if (rhs->getType() != OperandType::IMMEI32) return false;
            const int divisor = static_cast<ImmeI32Operand*>(rhs)->value;
            return divisor != 0 && divisor != -1;  // INT_MIN / -1 can trap too.
        }

        bool invariant(Instruction* inst, const Values& local)
        {
            bool ready = true;
            forEachUse(inst, [&](Operand* value) { ready &= !local.count(value); });
            return ready;
        }

        bool constantOffset(Instruction* inst)
        {
            if (inst->opcode != Operator::GETELEMENTPTR) return false;
            const auto& indices = static_cast<GEPInst*>(inst)->idxs;
            return std::all_of(
                indices.begin(), indices.end(), [](auto* index) { return index->getType() == OperandType::IMMEI32; });
        }

        // SSA inputs precede their non-PHI users in dominator preorder. Removing
        // each moved definition from 'local' exposes whole chains in one walk.
        std::vector<Instruction*> collect(const Loop& loop, const Analysis::DomInfo& dom, Function& f, Values& local)
        {
            for (auto* block : loop.members)
                for (auto* inst : block->insts)
                    if (auto* value = resultOf(inst)) local.insert(value);

            std::vector<Instruction*> moved;
            std::vector<Block*>       pending{loop.header};
            while (!pending.empty())
            {
                auto* block = pending.back();
                pending.pop_back();
                for (int child : dom.getDomTree()[block->blockId])
                    if (loop.members.count(f.getBlock(child))) pending.push_back(f.getBlock(child));

                bool guaranteed = block == loop.header;
                auto move       = [&](Instruction* inst) {
                    if (inst->opcode == Operator::PHI) return false;
                    if (!isScalarOp(inst))
                    {
                        guaranteed = false;
                        return false;
                    }
                    // Keep a constant displacement foldable into its load/store
                    // instead of extending a separate pointer live range per cell.
                    if (constantOffset(inst)) return false;
                    if ((!guaranteed && !canSpeculate(inst)) || !invariant(inst, local)) return false;
                    local.erase(resultOf(inst));
                    moved.push_back(inst);
                    return true;
                };
                auto& code = block->insts;
                code.erase(std::remove_if(code.begin(), code.end(), move), code.end());
            }
            return moved;
        }

        Block* guardedBody(const Loop& loop, Function& f)
        {
            const auto& code = loop.header->insts;
            if (code.back()->opcode != Operator::BR_COND) return nullptr;
            for (auto* inst : code)
                if (inst != code.back() && inst->opcode != Operator::PHI && !isScalarOp(inst)) return nullptr;
            auto* br  = static_cast<BrCondInst*>(code.back());
            auto* yes = f.getBlock(labelId(br->trueTar));
            auto* no  = f.getBlock(labelId(br->falseTar));
            if (loop.members.count(yes) == loop.members.count(no)) return nullptr;
            return loop.members.count(yes) ? yes : no;
        }

        // An entered loop reaches this prefix before any call, memory operation
        // or conditional branch. Only integer arithmetic blocked on a potentially
        // trapping division remains invariant here after the ordinary walk.
        std::vector<ArithmeticInst*> collectGuarded(Block& body, Values& local)
        {
            std::vector<ArithmeticInst*> moved;
            bool                         prefix = true;
            auto                         move   = [&](Instruction* inst) {
                if (inst->opcode == Operator::PHI) return false;
                prefix &= isScalarOp(inst);
                if (!prefix || !isArithmetic(inst->opcode) || !invariant(inst, local)) return false;
                auto* op = static_cast<ArithmeticInst*>(inst);
                if (op->dt != DataType::I32) return false;
                local.erase(op->res);
                moved.push_back(op);
                return true;
            };
            auto& code = body.insts;
            code.erase(std::remove_if(code.begin(), code.end(), move), code.end());
            return moved;
        }

        void guard(Function& f, Block& before, Block& header, Block& body, const std::vector<ArithmeticInst*>& moved)
        {
            auto*                                  work  = f.createBlock();
            auto*                                  join  = f.createBlock();
            auto*                                  from  = getLabelOperand(before.blockId);
            auto*                                  taken = getLabelOperand(work->blockId);
            auto*                                  end   = getLabelOperand(join->blockId);
            std::unordered_map<Operand*, Operand*> names;
            auto                                   rename = [&](Operand*& value) {
                if (auto it = names.find(value); it != names.end()) value = it->second;
            };

            // Replay just the pure first-iteration test. Both paths rejoin
            // before the header so all loop exits retain their original SSA.
            join->insertBack(before.insts.back());
            before.insts.pop_back();
            for (auto* inst : header.insts)
            {
                if (inst->isTerminator()) break;
                if (inst->opcode == Operator::PHI)
                {
                    auto* phi = static_cast<PhiInst*>(inst);
                    names.emplace(phi->res, phi->incomingVals.at(from));
                    continue;
                }
                auto* reg   = getRegOperand(f.getNewRegId());
                auto* clone = cloneInstruction(inst, reg);
                forEachUse(clone, rename);
                names.emplace(resultOf(inst), reg);
                before.insertBack(clone);
            }
            auto* br   = static_cast<BrCondInst*>(header.insts.back());
            auto* cond = br->cond;
            rename(cond);
            bool enter = labelId(br->trueTar) == body.blockId;
            before.insertBack(new BrCondInst(cond, enter ? taken : end, enter ? end : taken));
            replacePhiPredecessor(header, before.blockId, join->blockId);

            // On a zero-trip path these results have no users. Keep the old
            // register names at the join; DCE prunes intermediate, unused PHIs.
            for (auto* op : moved)
            {
                auto* value = op->res;
                op->res     = getRegOperand(f.getNewRegId());
                forEachUse(op, rename);
                names.emplace(value, op->res);
                work->insertBack(op);
                auto* phi = new PhiInst(op->dt, value);
                phi->addIncoming(getImmeI32Operand(0), from);
                phi->addIncoming(op->res, taken);
                join->insertFront(phi);
            }
            work->insertBack(new BrUncondInst(end));
        }

        void hoist(Function& f, const Loop& loop, const Analysis::DomInfo& dom)
        {
            if (loop.entries.empty()) return;
            Values                       local;
            auto                         moved = collect(loop, dom, f, local);
            auto*                        body  = guardedBody(loop, f);
            std::vector<ArithmeticInst*> guarded;
            if (body && body != loop.header) guarded = collectGuarded(*body, local);
            if (moved.empty() && guarded.empty()) return;
            auto* before = preheader(f, loop);
            before->insts.insert(before->insts.end() - 1, moved.begin(), moved.end());
            if (!guarded.empty()) guard(f, *before, *loop.header, *body, guarded);
        }
    }  // namespace

    void LICMPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;
        const auto& cfg         = *Analysis::AM.get<Analysis::CFG>(function);
        const auto& dom         = *Analysis::AM.get<Analysis::DomInfo>(function);
        const auto  initialSize = function.blocks.size();

        // Outermost first: a value moves straight to its outermost legal
        // preheader. Entry splits lie outside all yet-to-be-visited loops.
        std::vector<size_t> pending{0};
        while (!pending.empty())
        {
            const auto id = pending.back();
            pending.pop_back();
            const auto& children = dom.getDomTree()[id];
            pending.insert(pending.end(), children.begin(), children.end());
            const auto& preds = cfg.invG_id[id];
            if (std::any_of(preds.begin(), preds.end(), [&](size_t pred) { return dom.dominates(id, pred); }))
                hoist(function, findLoop(function.getBlock(id), cfg, dom), dom);
        }
        if (function.blocks.size() != initialSize) Analysis::AM.invalidate(function);
    }
}  // namespace ME
