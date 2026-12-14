#include <backend/mir/m_codegen.h>
#include <backend/target/target_instr_adapter.h>
#include <algorithm>
#include <numeric>

namespace BE
{
    namespace
    {
        struct Fragment
        {
            Block*  source   = nullptr;
            size_t  body     = 0;
            int     taken    = -1;
            int     jump     = -1;
            int     incoming = 0;
            bool    placed   = false;
            size_t  rank     = 0;
            int64_t start    = 0;
            int64_t branch   = 0;
        };

        // A machine block ends with RET, J, or Bcc + J. Stay in the original
        // order for clients that already encoded fallthrough into their MIR.
        class Layout
        {
            std::vector<int> alias;
            bool             fixed = false;

            int resolve(int id)
            {
                while (alias[id] != id)
                {
                    alias[id] = alias[alias[id]];
                    id        = alias[id];
                }
                return id;
            }

            void inspect(Block& block, const Targeting::TargetInstrAdapter& isa)
            {
                auto&       f   = blocks[block.blockId];
                const auto& seq = block.insts;
                f.source        = &block;
                f.body          = seq.size();
                if (!seq.empty() && isa.isReturn(seq.back())) return;
                if (seq.empty() || !isa.isUncondBranch(seq.back()))
                {
                    fixed = true;
                    if (!seq.empty() && isa.isCondBranch(seq.back())) f.taken = isa.extractBranchTarget(seq[--f.body]);
                    return;
                }
                f.jump = isa.extractBranchTarget(seq[--f.body]);
                if (f.body && isa.isCondBranch(seq[f.body - 1])) f.taken = isa.extractBranchTarget(seq[--f.body]);
            }

            void bypass(const Function& func)
            {
                // Link only roots: a cycle of empty jumps retains a self-loop,
                // while chains left by coalesced PHI moves disappear.
                for (auto& [id, _] : func.blocks)
                {
                    auto& f = blocks[id];
                    if (!f.body && f.jump >= 0 && f.taken < 0) alias[id] = resolve(f.jump);
                }
                auto redirect = [&](int& dest) {
                    if (dest < 0) return;
                    dest = resolve(dest);
                    ++blocks[dest].incoming;
                };
                for (auto& [id, _] : func.blocks)
                {
                    if (alias[id] != static_cast<int>(id)) continue;
                    redirect(blocks[id].jump);
                    redirect(blocks[id].taken);
                }
            }

            int priority(int id) const
            {
                const auto& f = blocks[id];
                // Keep private arms close to their tests. Deferring a string
                // of short exits can put every exit beyond conditional reach.
                return (f.incoming == 1) * 2 + (f.taken < 0);
            }

            void schedule(int entry)
            {
                // Reverse postorder keeps both arms before a diamond's join.
                std::vector<std::pair<int, bool>> pending{{resolve(entry), false}};
                while (!pending.empty())
                {
                    auto [id, finish] = pending.back();
                    pending.pop_back();
                    auto& f = blocks[id];
                    if (finish)
                    {
                        order.push_back(&f);
                        continue;
                    }
                    if (f.placed) continue;
                    f.placed = true;
                    pending.emplace_back(id, true);
                    if (f.jump < 0) continue;
                    int first = f.jump;
                    if (f.taken >= 0 && f.taken != first)
                    {
                        int other = f.taken;
                        if (priority(other) < priority(first)) std::swap(first, other);
                        pending.emplace_back(other, false);
                    }
                    pending.emplace_back(first, false);
                }
                std::reverse(order.begin(), order.end());
            }

            void rotateLoops()
            {
                if (order.size() < 4) return;
                for (size_t i = 0; i < order.size(); ++i) order[i]->rank = i;

                // [test, body..., latch -> test, exit] becomes
                // [body..., latch, test, exit]. Enter at the same test as
                // before, but fall through to it on every trip around the loop.
                std::vector<Fragment*> after(order.size());
                for (size_t i = 1; i + 2 < order.size(); ++i)
                {
                    auto* head = order[i];
                    if (head->taken < 0) continue;
                    const int body = order[i + 1]->source->blockId;
                    if (head->jump != body && head->taken != body) continue;
                    auto end = blocks[head->taken == body ? head->jump : head->taken].rank;
                    if (end <= i + 1) continue;
                    auto* latch = order[end - 1];
                    if (latch->taken >= 0 || latch->jump != static_cast<int>(head->source->blockId)) continue;
                    after[end - 1] = head;
                    order[i]       = nullptr;
                }

                // Each deferred header moves forward. Compact once, even
                // for deeply nested loops, without shifting whole subranges.
                size_t write = 0;
                for (size_t i = 0; i < order.size(); ++i)
                {
                    if (order[i]) order[write++] = order[i];
                    if (after[i]) order[write++] = after[i];
                }
            }

          public:
            std::vector<Fragment>  blocks;
            std::vector<Fragment*> order;

            Layout(const Function& func, const Targeting::TargetInstrAdapter& isa)
                : alias(func.blocks.rbegin()->first + 1), blocks(alias.size())
            {
                for (auto& [_, block] : func.blocks) inspect(*block, isa);
                if (fixed)
                {
                    for (auto& [id, _] : func.blocks) order.push_back(&blocks[id]);
                    return;
                }
                std::iota(alias.begin(), alias.end(), 0);
                bypass(func);
                schedule(func.blocks.begin()->first);
                rotateLoops();
            }
        };
    }  // namespace

    void MCodeGen::emitBlocks(Function& func, const Targeting::TargetInstrAdapter& isa)
    {
        if (func.blocks.empty()) return;
        Layout plan(func, isa);
        // Size the largest legal expansions in final layout order. Relaxation,
        // compression and omitting jumps can only bring the endpoints closer.
        int64_t pc = 0;
        for (auto* f : plan.order)
        {
            f->start  = pc;
            auto& seq = f->source->insts;
            for (size_t j = 0; j < f->body; ++j) pc += instructionBytes(seq[j]);
            f->branch = pc;
            for (size_t j = f->body; j < seq.size(); ++j) pc += instructionBytes(seq[j]);
        }

        for (size_t i = 0; i < plan.order.size(); ++i)
        {
            auto& f    = *plan.order[i];
            cur_block_ = f.source;
            out_ << ".L" << func.name << '_' << cur_block_->blockId << ":\n";
            auto& seq = cur_block_->insts;
            for (size_t j = 0; j < f.body; ++j) printInstruction(seq[j]);
            const int next = i + 1 < plan.order.size() ? static_cast<int>(plan.order[i + 1]->source->blockId) : -1;
            pc             = f.branch;
            if (f.taken >= 0 && f.taken != f.jump)
            {
                const bool invert = f.taken == next && f.jump >= 0;
                const int  target = invert ? f.jump : f.taken;
                printBranch(seq[f.body], target, invert, plan.blocks[target].start - pc);
                if (invert) continue;
                pc += instructionBytes(seq[f.body]);
            }
            if (f.jump >= 0 && f.jump != next) printBranch(seq.back(), f.jump, false, plan.blocks[f.jump].start - pc);
        }
    }
}  // namespace BE
