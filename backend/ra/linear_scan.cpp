#include <backend/ra/linear_scan.h>
#include <backend/common/cfg_builder.h>
#include <algorithm>
#include <memory>
#include <queue>
#include <unordered_map>

namespace BE::RA
{
    namespace
    {
        using Adapter = Targeting::TargetInstrAdapter;
        using RegInfo = Targeting::TargetRegInfo;
        using Labels  = std::vector<uint32_t>;

        bool fp(Register r) { return r.dt->dt == DataType::Type::FLOAT; }

        // Aliases share interference, not operand spelling: w0 and x0 are one
        // resource, but s0 and w0 can be live at the same time.
        uint64_t key(Register r) { return (uint64_t(r.rId) << 2) | (r.isVreg << 1) | fp(r); }

        struct Range
        {
            uint32_t block;
            int      begin, end;
        };

        struct Interval
        {
            Register               reg;
            std::vector<Range>     ranges;
            std::vector<Interval*> hints;
            int                    assigned    = -1;  // Pool index during allocation.
            int                    slot        = -1;
            int                    phys        = -1;  // Final register or instruction-local spill temporary.
            double                 cost        = 0;
            bool                   crossesCall = false;

            explicit Interval(Register r) : reg(r) {}

            int      start() const { return ranges.front().begin; }
            int      end() const { return ranges.back().end; }
            Register storage() const { return Register(phys, reg.dt); }

            void use(uint32_t block, int first, int pos)
            {
                if (ranges.empty() || ranges.back().block != block)
                    ranges.push_back({block, first, pos + 1});
                else
                    ranges.back().end = pos + 1;
            }

            void define(uint32_t block, int pos)
            {
                if (ranges.empty() || ranges.back().begin != pos) ranges.push_back({block, pos, pos + 1});
            }

            void compact(const std::vector<int>& calls)
            {
                std::sort(ranges.begin(), ranges.end(), [](Range a, Range b) { return a.begin < b.begin; });
                size_t count  = 0;
                int    length = 0;
                for (Range range : ranges)
                {
                    length += range.end - range.begin;
                    if (count && ranges[count - 1].end == range.begin)
                        ranges[count - 1].end = range.end;
                    else
                        ranges[count++] = range;
                }
                ranges.resize(count);
                // Caller-clobbered registers share the same mask. Keep each
                // call once, separate from fixed argument and return ranges.
                for (auto r : ranges)
                {
                    auto it = std::lower_bound(calls.begin(), calls.end(), r.begin);
                    if (it == calls.end() || *it >= r.end) continue;
                    crossesCall = true;
                    break;
                }
                // A short-lived temporary should not evict a hot loop value
                // solely because the temporary spans only two positions.
                cost /= length + 16.0;
            }
        };

        using Intervals = std::unordered_map<uint64_t, Interval>;

        Labels blockOrder(const MIR::CFG& cfg)
        {
            Labels                                   order;
            std::vector<bool>                        visited(cfg.graph_id.size());
            std::vector<std::pair<uint32_t, size_t>> stack;
            for (auto& [root, _] : cfg.blocks)
            {
                if (visited[root]) continue;
                size_t start = order.size();
                stack.emplace_back(root, 0);
                visited[root] = true;
                while (!stack.empty())
                {
                    auto& [id, next] = stack.back();
                    if (next == cfg.graph_id[id].size())
                    {
                        order.push_back(id);
                        stack.pop_back();
                        continue;
                    }
                    auto succ = cfg.graph_id[id][next++];
                    if (visited[succ]) continue;
                    visited[succ] = true;
                    stack.emplace_back(succ, 0);
                }
                std::reverse(order.begin() + start, order.end());
            }
            return order;
        }

        // Use backedge spans in reverse postorder as a cheap estimate of loop
        // activity. This changes spill preferences, never correctness.
        std::vector<int> blockWeights(const MIR::CFG& cfg, const Labels& order)
        {
            std::vector<size_t> rank(cfg.graph_id.size());
            for (size_t i = 0; i < order.size(); ++i) rank[order[i]] = i;
            std::vector<int> weights(order.size() + 1);
            for (size_t i = 0; i < order.size(); ++i)
                for (auto succ : cfg.graph_id[order[i]])
                {
                    if (rank[succ] > i) continue;
                    ++weights[rank[succ]];
                    --weights[i + 1];
                }
            int depth = 0;
            for (int& weight : weights)
            {
                depth += weight;
                weight = 1 << (3 * std::min(depth, 3));
            }
            return weights;
        }

        class Liveness
        {
            const MIR::CFG&       cfg;
            const Adapter&        isa;
            Intervals&            regs;
            std::vector<int>      calls;
            std::vector<Register> uses, defs;
            std::vector<Range>    blocks;

            // A generation stamp allows one sparse backward traversal per
            // register without a blocks x registers matrix or repeated clears.
            struct Last
            {
                Interval* reg   = nullptr;
                size_t    index = 0;
            };
            std::vector<Last> last;
            Labels            pending;

            Interval* record(Register r, int weight)
            {
                if (!r.isVreg)
                {
                    auto it = regs.find(key(r));
                    return it == regs.end() ? nullptr : &it->second;
                }
                auto& live = regs.try_emplace(key(r), r).first->second;
                if (r.dt->dl == DataType::Length::B64) live.reg.dt = r.dt;
                live.cost += weight;
                return &live;
            }

            void scan(MInstruction* inst, uint32_t id, int pos, int weight)
            {
                uses.clear();
                defs.clear();
                isa.enumUses(inst, uses);
                isa.enumDefs(inst, defs);

                // Uses precede definitions even for tied operands such as
                // MOVK. A dying source may share the result's register.
                for (auto r : uses)
                    if (auto* live = record(r, weight)) live->use(id, blocks[id].begin, pos);
                for (auto r : defs)
                    if (auto* live = record(r, weight)) live->define(id, pos + 1);
                if (isa.isCall(inst)) calls.push_back(pos + 1);
                if (uses.size() != 1 || defs.size() != 1 || !isa.isCopy(inst)) return;
                auto src = regs.find(key(uses[0]));
                auto dst = regs.find(key(defs[0]));
                if (src == regs.end() || dst == regs.end() || fp(uses[0]) != fp(defs[0])) return;
                if (uses[0].isVreg) src->second.hints.push_back(&dst->second);
                if (defs[0].isVreg) dst->second.hints.push_back(&src->second);
            }

            void propagate(Interval& live)
            {
                auto& ranges = live.ranges;
                for (size_t i = 0; i < ranges.size(); ++i)
                {
                    auto id  = ranges[i].block;
                    last[id] = {&live, i};
                    if (ranges[i].begin == blocks[id].begin) pending.push_back(id);
                }
                // An upward-exposed use makes each predecessor's last value
                // live to the edge. Only blocks with no definition propagate
                // further; other local live-ins were already seeded above.
                while (!pending.empty())
                {
                    auto id = pending.back();
                    pending.pop_back();
                    for (auto pred : cfg.inv_graph_id[id])
                    {
                        auto& tail = last[pred];
                        if (tail.reg == &live)
                        {
                            ranges[tail.index].end = blocks[pred].end;
                            continue;
                        }
                        tail = {&live, ranges.size()};
                        ranges.push_back(blocks[pred]);
                        pending.push_back(pred);
                    }
                }
                live.compact(calls);
            }

          public:
            Liveness(const MIR::CFG& graph, const Adapter& adapter, Intervals& intervals)
                : cfg(graph), isa(adapter), regs(intervals), blocks(cfg.graph_id.size()), last(blocks.size())
            {}

            void build(const RegInfo& ri)
            {
                for (int id : ri.intRegs()) regs.try_emplace(key(Register(id, I64)), Register(id, I64));
                for (int id : ri.floatRegs()) regs.try_emplace(key(Register(id, F64)), Register(id, F64));
                auto order   = blockOrder(cfg);
                auto weights = blockWeights(cfg, order);
                int  pos     = 0;
                for (size_t i = 0; i < order.size(); ++i)
                {
                    auto  id   = order[i];
                    auto& code = cfg.blocks.at(id)->insts;
                    blocks[id] = {id, pos, pos + 2 * std::max(1, static_cast<int>(code.size()))};
                    for (auto* inst : code)
                    {
                        scan(inst, id, pos, weights[i]);
                        pos += 2;
                    }
                    pos = blocks[id].end;
                }
                for (auto& [_, live] : regs) propagate(live);
            }
        };

        struct Physical
        {
            int  index;
            bool preserved;
            struct Occupant
            {
                int       begin;
                Interval* owner;
            };
            // Indexed by exclusive end. The first entry after a position
            // is either its live occupant or the next range after a hole.
            std::map<int, Occupant> active;

            Physical(int i, bool saved, Interval& fixed) : index(i), preserved(saved) { claim(fixed); }

            void claim(Interval& live)
            {
                live.assigned = index;
                for (auto r : live.ranges) active.emplace(r.end, Occupant{r.begin, &live});
            }

            void evict(Interval& live)
            {
                for (auto r : live.ranges) active.erase(r.end);
                live.assigned = -1;
            }

            bool available(const Interval& live, Interval*& victim)
            {
                if (live.crossesCall && !preserved) return false;
                while (!active.empty() && active.begin()->first <= live.start()) active.erase(active.begin());
                for (auto range : live.ranges)
                {
                    auto it = active.upper_bound(range.begin);
                    while (it != active.end() && it->second.begin < range.end)
                    {
                        auto* owner = it->second.owner;
                        if (!owner->reg.isVreg || owner->cost >= live.cost || (victim && victim != owner)) return false;
                        victim = owner;
                        ++it;
                    }
                }
                return true;
            }
        };

        using Bank = std::vector<Physical>;

        Bank bank(Intervals& regs, const std::vector<int>& pool, const std::vector<int>& saved, DataType* type)
        {
            Bank result;
            result.reserve(pool.size());
            for (int id : pool)
            {
                bool preserved = std::find(saved.begin(), saved.end(), id) != saved.end();
                result.emplace_back(result.size(), preserved, regs.at(key(Register(id, type))));
            }
            return result;
        }

        void assign(Interval& live, Bank& pool)
        {
            for (auto* hint : live.hints)
            {
                if (hint->assigned < 0) continue;
                Interval* victim = nullptr;
                auto&     reg    = pool[hint->assigned];
                if (reg.available(live, victim) && !victim) return reg.claim(live);
            }
            Interval* best = nullptr;
            for (auto& reg : pool)
            {
                Interval* victim = nullptr;
                if (!reg.available(live, victim)) continue;
                if (!victim) return reg.claim(live);
                if (!best || victim->cost < best->cost) best = victim;
            }
            if (!best) return;
            auto& reg = pool[best->assigned];
            reg.evict(*best);
            reg.claim(live);
        }

        bool assignLocations(Intervals& regs, const RegInfo& ri, MFrameInfo& frame)
        {
            Bank                   gpr = bank(regs, ri.intRegs(), ri.calleeSavedIntRegs(), I64);
            Bank                   fpr = bank(regs, ri.floatRegs(), ri.calleeSavedFloatRegs(), F64);
            std::vector<Interval*> order;
            for (auto& [_, live] : regs)
                if (live.reg.isVreg) order.push_back(&live);
            std::sort(order.begin(), order.end(), [](auto* a, auto* b) {
                if (a->start() != b->start()) return a->start() < b->start();
                return key(a->reg) < key(b->reg);
            });
            for (auto* live : order) assign(*live, fp(live->reg) ? fpr : gpr);

            // Commit slots only after eviction decisions. A slot of either
            // bank can be recycled as soon as its final range expires.
            using Slot     = std::pair<int, int>;
            using FreeList = std::priority_queue<Slot, std::vector<Slot>, std::greater<Slot>>;
            FreeList word, wide;
            for (auto* live : order)
            {
                if (live->assigned >= 0)
                {
                    auto& pool = fp(live->reg) ? ri.floatRegs() : ri.intRegs();
                    live->phys = pool[live->assigned];
                    continue;
                }
                int   width = live->reg.dt->getDataWidth();
                auto& slots = width == 4 ? word : wide;
                if (!slots.empty() && slots.top().first <= live->start())
                {
                    live->slot = slots.top().second;
                    slots.pop();
                }
                else
                    live->slot = frame.createSpillSlot(width, width);
                slots.emplace(live->end(), live->slot);
            }
            return !word.empty() || !wide.empty();
        }

        class Rewriter
        {
            const Adapter&         isa;
            Intervals&             regs;
            std::vector<Register>  uses, defs;
            std::vector<Interval*> reloads, stores;
            struct Temp
            {
                int       id;
                Interval* cached;
            };
            std::vector<Temp> gpr, fpr;

            void flush()
            {
                for (auto& temp : gpr) temp.cached = nullptr;
                for (auto& temp : fpr) temp.cached = nullptr;
            }

            // Dedicated spill temporaries retain their last value until they
            // are reused, a call clobbers them, or control leaves the block.
            bool scratch(Interval& live, const std::vector<Interval*>& busy)
            {
                auto& temps = fp(live.reg) ? fpr : gpr;
                for (auto& temp : temps)
                    if (temp.cached == &live) return true;
                for (auto& temp : temps)
                {
                    if (std::find(busy.begin(), busy.end(), temp.cached) != busy.end()) continue;
                    temp.cached = &live;
                    live.phys   = temp.id;
                    return false;
                }
                ERROR("Insufficient %s spill temporaries", fp(live.reg) ? "floating-point" : "integer");
            }

            void spilled(const std::vector<Register>& operands, std::vector<Interval*>& list)
            {
                list.clear();
                for (auto r : operands)
                {
                    if (!r.isVreg) continue;
                    auto& live = regs.at(key(r));
                    if (live.slot >= 0 && std::find(list.begin(), list.end(), &live) == list.end())
                        list.push_back(&live);
                }
            }

            // Fold a spill into a copy by transferring directly between
            // the slot and the other operand. Reserved registers such as
            // AArch64 SP may be legal move operands but not load/store data.
            bool foldCopy(MInstruction* inst)
            {
                if (reloads.empty() == stores.empty() || uses.size() != 1 || defs.size() != 1 || !isa.isCopy(inst))
                    return false;
                bool     load  = stores.empty();
                auto*    live  = load ? reloads.front() : stores.front();
                Register other = load ? defs.front() : uses.front();
                auto     it    = regs.find(key(other));
                if (it == regs.end() || uses.front().dt != live->reg.dt || defs.front().dt != live->reg.dt)
                    return false;
                for (auto& temp : fp(other) ? fpr : gpr)
                {
                    if (temp.cached != live) continue;
                    if (load) return false;
                    temp.cached = nullptr;
                }
                live->phys = other.isVreg ? it->second.phys : static_cast<int>(other.rId);
                return true;
            }

            void bind(Block& block, MInstruction* inst)
            {
                spilled(uses, reloads);
                spilled(defs, stores);
                bool folded = foldCopy(inst);
                for (auto* live : reloads)
                    if (folded || !scratch(*live, reloads))
                        isa.insertReloadBefore(&block, std::prev(block.insts.end()), live->storage(), live->slot);
                // Tied definitions keep their input temporary. Other results
                // may recycle a source, even on a three-input instruction.
                if (!folded)
                    for (auto* live : stores) scratch(*live, stores);
            }

            void operands(MInstruction* inst)
            {
                uses.clear();
                defs.clear();
                isa.enumUses(inst, uses);
                isa.enumDefs(inst, defs);
            }

            void replace(MInstruction* inst)
            {
                for (auto r : uses)
                    if (r.isVreg) isa.replaceUse(inst, r, Register(regs.at(key(r)).phys, r.dt));
                for (auto r : defs)
                    if (r.isVreg) isa.replaceDef(inst, r, Register(regs.at(key(r)).phys, r.dt));
            }

          public:
            Rewriter(const Adapter& adapter, const RegInfo& info, Intervals& intervals) : isa(adapter), regs(intervals)
            {
                for (int id : info.intScratchRegs()) gpr.push_back({id, nullptr});
                for (int id : info.floatScratchRegs()) fpr.push_back({id, nullptr});
            }

            void rewrite(Block& block, bool spills)
            {
                if (!spills)
                {
                    for (auto* inst : block.insts)
                    {
                        operands(inst);
                        replace(inst);
                    }
                    return;
                }
                flush();
                std::deque<MInstruction*> original;
                original.swap(block.insts);
                for (auto* inst : original)
                {
                    block.insts.push_back(inst);
                    operands(inst);
                    bind(block, inst);
                    replace(inst);
                    if (isa.isCall(inst)) flush();
                    for (auto* live : stores)
                        isa.insertSpillAfter(&block, std::prev(block.insts.end()), live->storage(), live->slot);
                }
            }
        };
    }  // namespace

    void LinearScanRA::allocateFunction(Function& func, const RegInfo& regInfo)
    {
        const auto* selected = adapter ? adapter : Targeting::g_adapter;
        ASSERT(selected);
        const auto&               isa = *selected;
        std::unique_ptr<MIR::CFG> cfg(MIR::CFGBuilder(&isa).buildCFGForFunction(&func));
        if (!cfg) return;
        Intervals regs;
        Liveness(*cfg, isa, regs).build(regInfo);
        bool     spills = assignLocations(regs, regInfo, func.frameInfo);
        Rewriter rewrite(isa, regInfo, regs);
        for (auto& [_, block] : func.blocks) rewrite.rewrite(*block, spills);
    }
}  // namespace BE::RA
