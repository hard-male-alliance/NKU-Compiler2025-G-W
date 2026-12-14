#include <middleend/pass/sccp.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <deque>
#include <memory>
#include <queue>
#include <unordered_map>

namespace ME
{
    namespace
    {
        int   integer(Operand* op) { return static_cast<ImmeI32Operand*>(op)->value; }
        float real(Operand* op) { return static_cast<ImmeF32Operand*>(op)->value; }

        Operand* foldInteger(Operator op, int a, int b)
        {
            // LLVM i32 arithmetic wraps, whereas signed overflow in the compiler is undefined.
            const auto x = static_cast<uint32_t>(a), y = static_cast<uint32_t>(b);
            switch (op)
            {
                case Operator::ADD: return getImmeI32Operand(x + y);
                case Operator::SUB: return getImmeI32Operand(x - y);
                case Operator::MUL: return getImmeI32Operand(x * y);
                case Operator::DIV:
                case Operator::MOD:
                    if (b == 0 || (a == INT_MIN && b == -1)) return nullptr;
                    return getImmeI32Operand(op == Operator::DIV ? a / b : a % b);
                case Operator::BITXOR: return getImmeI32Operand(a ^ b);
                case Operator::BITAND: return getImmeI32Operand(a & b);
                case Operator::SHL: return y < 32 ? getImmeI32Operand(x << y) : nullptr;
                case Operator::ASHR: return y < 32 ? getImmeI32Operand(a >> y) : nullptr;
                case Operator::LSHR: return y < 32 ? getImmeI32Operand(x >> y) : nullptr;
                default: return nullptr;
            }
        }

        Operand* foldArithmetic(ArithmeticInst& op, Operand* lhs, Operand* rhs)
        {
            if (op.dt == DataType::I32) return foldInteger(op.opcode, integer(lhs), integer(rhs));
            if (op.dt == DataType::I64 && op.opcode == Operator::MUL)
            {
                // Tensor byte lengths are i64; immediates in this IR are signed i32.
                int64_t n = int64_t(integer(lhs)) * integer(rhs);
                return n >= INT_MIN && n <= INT_MAX ? getImmeI32Operand(static_cast<int>(n)) : nullptr;
            }
            if (op.dt != DataType::F32) return nullptr;
            const float a = real(lhs), b = real(rhs);
            switch (op.opcode)
            {
                case Operator::FADD: return getImmeF32Operand(a + b);
                case Operator::FSUB: return getImmeF32Operand(a - b);
                case Operator::FMUL: return getImmeF32Operand(a * b);
                case Operator::FDIV: return getImmeF32Operand(a / b);
                default: return nullptr;
            }
        }

        bool compare(ICmpOp op, int a, int b)
        {
            const auto x = static_cast<uint32_t>(a), y = static_cast<uint32_t>(b);
            switch (op)
            {
                case ICmpOp::EQ: return a == b;
                case ICmpOp::NE: return a != b;
                case ICmpOp::UGT: return x > y;
                case ICmpOp::UGE: return x >= y;
                case ICmpOp::ULT: return x < y;
                case ICmpOp::ULE: return x <= y;
                case ICmpOp::SGT: return a > b;
                case ICmpOp::SGE: return a >= b;
                case ICmpOp::SLT: return a < b;
                case ICmpOp::SLE: return a <= b;
            }
            ERROR("Unknown integer predicate");
        }

        bool compare(FCmpOp op, float a, float b)
        {
            const bool unordered = std::isunordered(a, b);
            switch (op)
            {
                case FCmpOp::OEQ: return a == b;
                case FCmpOp::OGT: return a > b;
                case FCmpOp::OGE: return a >= b;
                case FCmpOp::OLT: return a < b;
                case FCmpOp::OLE: return a <= b;
                case FCmpOp::ONE: return !unordered && a != b;
                case FCmpOp::ORD: return !unordered;
                case FCmpOp::UEQ: return unordered || a == b;
                case FCmpOp::UGT: return unordered || a > b;
                case FCmpOp::UGE: return unordered || a >= b;
                case FCmpOp::ULT: return unordered || a < b;
                case FCmpOp::ULE: return unordered || a <= b;
                case FCmpOp::UNE: return a != b;
                case FCmpOp::UNO: return unordered;
            }
            ERROR("Unknown floating-point predicate");
        }

        Operand* fold(Instruction* inst, Operand* a, Operand* b)
        {
            switch (inst->opcode)
            {
                case Operator::ICMP:
                    return getImmeI32Operand(compare(static_cast<IcmpInst*>(inst)->cond, integer(a), integer(b)));
                case Operator::FCMP:
                    return getImmeI32Operand(compare(static_cast<FcmpInst*>(inst)->cond, real(a), real(b)));
                case Operator::ZEXT: return integer(a) >= 0 ? a : nullptr;
                case Operator::SITOFP: return getImmeF32Operand(static_cast<float>(integer(a)));
                case Operator::FPTOSI:
                {
                    float x = real(a);
                    return x >= -0x1p31f && x < 0x1p31f ? getImmeI32Operand(static_cast<int>(x)) : nullptr;
                }
                default: return foldArithmetic(*static_cast<ArithmeticInst*>(inst), a, b);
            }
        }

        // A pending definition has no executable input yet. An address whose
        // index varies can still identify the one object a store may clobber.
        struct Value
        {
            enum Kind
            {
                Pending,
                Constant,
                Address,
                Varying
            } kind          = Pending;
            Operand* data   = nullptr;
            int64_t  offset = 0;

            static Value varying(Operand* base = nullptr) { return {Varying, base}; }
            static Value constant(Operand* op) { return op ? Value{Constant, op} : varying(); }

            bool operator==(Value rhs) const { return kind == rhs.kind && data == rhs.data && offset == rhs.offset; }

            bool merge(Value rhs)
            {
                if (rhs.kind == Pending || *this == rhs) return false;
                if (kind != Pending) rhs = varying(data == rhs.data ? data : nullptr);
                if (*this == rhs) return false;
                *this = rhs;
                return true;
            }
        };

        // Share both data and index pages between CFG edges. A store copies
        // at most one path; a join can skip an entire unchanged subtree.
        template <class T>
        struct Page
        {
            static constexpr size_t width = 64;
            using Cells                   = std::array<T, width>;
            std::shared_ptr<Cells> cells;

            Page() : cells(varying().cells) {}
            explicit Page(const T& fill) : cells(std::make_shared<Cells>()) { cells->fill(fill); }

            static const Page& varying()
            {
                static const Page page(T::varying());
                return page;
            }

            bool     operator==(const Page& rhs) const { return cells == rhs.cells || *cells == *rhs.cells; }
            const T& at(uint64_t index) const { return (*cells)[index % width]; }

            Cells& writable()
            {
                if (cells.use_count() > 1) cells = std::make_shared<Cells>(*cells);
                return *cells;
            }

            void merge(const Page& rhs)
            {
                if (*this == rhs) return;
                auto& dest = writable();
                for (size_t i = 0; i < width; ++i) dest[i].merge((*rhs.cells)[i]);
            }
        };

        struct Object
        {
            using Leaf                   = Page<Value>;
            using Directory              = Page<Leaf>;
            static constexpr size_t span = Leaf::width * Directory::width;

            Directory                               fill;
            std::unordered_map<uint64_t, Directory> pages;

            bool operator==(const Object& rhs) const { return fill == rhs.fill && pages == rhs.pages; }

            const Directory& page(uint64_t id) const
            {
                auto it = pages.find(id);
                return it == pages.end() ? fill : it->second;
            }

            Value read(uint64_t index) const { return page(index / span).at(index / Leaf::width).at(index); }

            void store(uint64_t index, Value value)
            {
                auto& dir = pages.try_emplace(index / span, fill).first->second;
                if (dir.at(index / Leaf::width).at(index) == value) return;
                auto& leaf                           = dir.writable()[(index / Leaf::width) % Directory::width];
                leaf.writable()[index % Leaf::width] = value;
            }

            void merge(const Object& rhs)
            {
                for (auto& [index, block] : pages) block.merge(rhs.page(index));
                if (fill == Directory::varying()) return;
                for (auto& [index, block] : rhs.pages)
                {
                    auto [it, inserted] = pages.try_emplace(index, fill);
                    if (inserted) it->second.merge(block);
                }
                fill.merge(rhs.fill);
            }

            bool pruneDefaults()
            {
                for (auto it = pages.begin(); it != pages.end();)
                {
                    if (it->second == fill)
                        it = pages.erase(it);
                    else
                        ++it;
                }
                return pages.empty() && fill == Directory::varying();
            }
        };
        using Memory = std::unordered_map<Operand*, Object>;

        void mergeMemory(Memory& memory, const Memory& other)
        {
            for (auto it = memory.begin(); it != memory.end();)
            {
                auto match = other.find(it->first);
                if (match == other.end())
                {
                    it = memory.erase(it);
                    continue;
                }
                it->second.merge(match->second);
                ++it;
            }
        }

        struct BlockState
        {
            std::vector<size_t> incoming;
            std::vector<size_t> outgoing;
            Memory              memory;
            size_t              rank    = 0;
            bool                started = false;
            bool                queued  = false;

            bool reaches(size_t next) const
            {
                return std::find(outgoing.begin(), outgoing.end(), next) != outgoing.end();
            }

            bool publish(Memory next)
            {
                // Join with every previously published fact. Loop-carried
                // clobbers can only lose precision, even on staggered backedges.
                if (started) mergeMemory(next, memory);
                started = true;
                for (auto it = next.begin(); it != next.end();)
                {
                    if (it->second.pruneDefaults())
                        it = next.erase(it);
                    else
                        ++it;
                }
                if (next == memory) return false;
                memory = std::move(next);
                return true;
            }
        };

        struct Use
        {
            size_t       block;
            Instruction* inst;
        };

        bool touchesMemory(Instruction* inst)
        {
            return inst->opcode == Operator::LOAD || inst->opcode == Operator::STORE || inst->opcode == Operator::CALL;
        }

        class Solver
        {
            Function&                                 function;
            const std::vector<size_t>&                postorder;
            std::vector<BlockState>                   blocks;
            std::vector<Value>                        values;
            std::vector<std::vector<Use>>             users;
            std::unordered_map<Operand*, AllocaInst*> locals;
            std::vector<Operand*>                     pointerArgs;
            std::deque<Use>                           work;
            std::priority_queue<size_t>               ready;

            void indexBlock(Block& block)
            {
                for (auto* inst : block.insts)
                {
                    if (inst->opcode == Operator::ALLOCA)
                        locals.emplace(resultOf(inst), static_cast<AllocaInst*>(inst));
                    forEachUse(inst, [&](Operand* op) {
                        if (op->getType() == OperandType::REG) users[op->getRegNum()].push_back({block.blockId, inst});
                    });
                }
            }

            Value value(Operand* op) const
            {
                switch (op->getType())
                {
                    case OperandType::REG: return values[op->getRegNum()];
                    case OperandType::IMMEI32:
                    case OperandType::IMMEF32: return Value::constant(op);
                    case OperandType::GLOBAL: return {Value::Address, op};
                    default: return Value::varying();
                }
            }

            void schedule(size_t id)
            {
                if (blocks[id].queued) return;
                blocks[id].queued = true;
                ready.push(blocks[id].rank);
            }

            void update(Operand* result, Value next)
            {
                if (!result || !values[result->getRegNum()].merge(next)) return;
                for (auto use : users[result->getRegNum()])
                {
                    if (!blocks[use.block].started) continue;
                    if (touchesMemory(use.inst) || use.inst->opcode == Operator::PHI)
                        schedule(use.block);
                    else
                        work.push_back(use);
                }
            }

            void activate(size_t from, Operand* target)
            {
                size_t to = labelId(target);
                if (blocks[from].reaches(to)) return;
                blocks[from].outgoing.push_back(to);
                blocks[to].incoming.push_back(from);
                schedule(to);
            }

            Value address(GEPInst& gep) const
            {
                auto base = value(gep.basePtr);
                if (base.kind != Value::Address) return base;
                if (!gep.dims.empty() || gep.idxs.size() != 1 || (gep.dt != DataType::I32 && gep.dt != DataType::F32))
                    return Value::varying(base.data);
                auto index = value(gep.idxs[0]);
                if (index.kind == Value::Pending) return {};
                if (index.kind != Value::Constant) return Value::varying(base.data);
                base.offset += integer(index.data);
                return base;
            }

            Value evaluate(size_t id, Instruction* inst) const
            {
                if (inst->opcode == Operator::PHI)
                {
                    Value result;
                    for (auto [label, op] : static_cast<PhiInst*>(inst)->incomingVals)
                        if (blocks[labelId(label)].reaches(id)) result.merge(value(op));
                    return result;
                }
                if (inst->opcode == Operator::GETELEMENTPTR) return address(*static_cast<GEPInst*>(inst));
                if (inst->opcode == Operator::ALLOCA)
                    return id == 0 ? Value{Value::Address, resultOf(inst)} : Value::varying(resultOf(inst));
                if (!isScalarOp(inst)) return Value::varying();
                if (inst->opcode == Operator::ICMP)
                {
                    auto* cmp = static_cast<IcmpInst*>(inst);
                    if (cmp->lhs == cmp->rhs) return Value::constant(getImmeI32Operand(compare(cmp->cond, 0, 0)));
                }

                Value args[2];
                int   count = 0;
                forEachUse(inst, [&](Operand* op) { args[count++] = value(op); });
                for (int i = 0; i < count; ++i)
                    if (args[i].kind != Value::Constant) return args[i];
                return Value::constant(fold(inst, args[0].data, args[1].data));
            }

            void visit(size_t id, Instruction* inst)
            {
                if (inst->opcode == Operator::BR_UNCOND) return activate(id, static_cast<BrUncondInst*>(inst)->target);
                if (inst->opcode == Operator::BR_COND)
                {
                    auto* br   = static_cast<BrCondInst*>(inst);
                    auto  cond = value(br->cond);
                    if (cond.kind == Value::Pending) return;
                    if (cond.kind != Value::Constant || integer(cond.data)) activate(id, br->trueTar);
                    if (cond.kind != Value::Constant || !integer(cond.data)) activate(id, br->falseTar);
                    return;
                }
                if (auto* result = resultOf(inst)) update(result, evaluate(id, inst));
            }

            void forgetExternal(Memory& memory, Operand* keep = nullptr) const
            {
                for (auto it = memory.begin(); it != memory.end();)
                {
                    if (it->first != keep && !locals.count(it->first))
                        it = memory.erase(it);
                    else
                        ++it;
                }
            }

            // An argument is a stable base for its own offsets, but may point
            // into any global or overlap any other argument at an unknown offset.
            void clobberAliases(Memory& memory, Operand* base) const
            {
                if (!base) return memory.clear();
                if (base->getType() == OperandType::GLOBAL)
                {
                    for (auto* ptr : pointerArgs) memory.erase(ptr);
                    return;
                }
                if (!locals.count(base)) forgetExternal(memory, base);
            }

            void transferBuffer(Memory& memory, const CallInst& inst) const
            {
                auto dest = value(inst.args[0].second);
                auto src  = value(inst.args[1].second);
                bool zero = inst.funcName == "llvm.memset.p0.i64";
                if (!zero && dest.kind == Value::Address && dest == src) return;
                clobberAliases(memory, dest.data);
                memory.erase(dest.data);
                auto local = locals.find(dest.data);
                if (dest.kind != Value::Address || dest.offset || local == locals.end()) return;
                auto* slot  = local->second;
                auto  bytes = value(inst.args[2].second);
                if (slot->dims.size() != 1 || bytes.kind != Value::Constant ||
                    integer(bytes.data) != 4LL * slot->dims[0])
                    return;
                if (zero)
                {
                    if (src.kind != Value::Constant || integer(src.data)) return;
                    auto fill              = slot->dt == DataType::F32 ? Value::constant(getImmeF32Operand(0))
                                                                       : Value::constant(getImmeI32Operand(0));
                    memory[dest.data].fill = Object::Directory(Object::Leaf(fill));
                    return;
                }
                // Whole-tensor assignments can share pages until the next write.
                if (src.kind != Value::Address || src.offset || !locals.count(src.data)) return;
                auto* source = locals.at(src.data);
                if (slot->dt != source->dt || slot->dims != source->dims) return;
                auto it = memory.find(src.data);
                if (it != memory.end()) memory.emplace(dest.data, it->second);
            }

            void call(Memory& memory, const CallInst& inst) const
            {
                if (inst.funcName == "llvm.memset.p0.i64" || inst.funcName == "llvm.memmove.p0.p0.i64")
                    return transferBuffer(memory, inst);
                if (inst.funcName == "llvm.stacksave" || inst.funcName == "llvm.stackrestore") return;

                // SysY has no pointer-valued storage. A call can reach globals
                // and objects passed by address, but not other local arrays.
                forgetExternal(memory);
                for (auto [type, arg] : inst.args)
                {
                    if (type != DataType::PTR) continue;
                    auto* base = value(arg).data;
                    if (!base) return memory.clear();
                    memory.erase(base);
                }
            }

            void transfer(Memory& memory, Instruction* inst)
            {
                if (inst->opcode == Operator::STORE)
                {
                    auto& store = *static_cast<StoreInst*>(inst);
                    auto  ptr   = value(store.ptr);
                    clobberAliases(memory, ptr.data);
                    if (ptr.kind == Value::Address)
                        memory[ptr.data].store(ptr.offset, value(store.val));
                    else
                        memory.erase(ptr.data);
                    return;
                }
                if (inst->opcode == Operator::CALL)
                {
                    auto& invoke = *static_cast<CallInst*>(inst);
                    call(memory, invoke);
                    return update(invoke.res, Value::varying());
                }
                auto& load = *static_cast<LoadInst*>(inst);
                auto  ptr  = value(load.ptr);
                if (ptr.kind == Value::Pending) return;
                auto it = memory.find(ptr.data);
                auto v =
                    ptr.kind == Value::Address && it != memory.end() ? it->second.read(ptr.offset) : Value::varying();
                update(load.res, v);
            }

            // First activation visits the block in program order. Thereafter
            // SSA changes go directly to users; only memory and PHIs need a
            // replay when an additional predecessor becomes feasible.
            void scan(size_t id)
            {
                auto& state  = blocks[id];
                state.queued = false;
                Memory memory;
                auto   pred = state.incoming.begin();
                if (pred != state.incoming.end()) memory = blocks[*pred++].memory;
                for (; !memory.empty() && pred != state.incoming.end(); ++pred)
                    mergeMemory(memory, blocks[*pred].memory);

                for (auto* inst : function.getBlock(id)->insts)
                {
                    if (touchesMemory(inst))
                        transfer(memory, inst);
                    else if (!state.started || inst->opcode == Operator::PHI)
                        visit(id, inst);
                }
                if (state.publish(std::move(memory)))
                    for (auto target : state.outgoing) schedule(target);
            }

            void rewrite()
            {
                Replacements replacements;
                for (size_t reg = 0; reg < values.size(); ++reg)
                    if (values[reg].kind == Value::Constant) replacements.add(getRegOperand(reg), values[reg].data);
                // SimplifyCFG owns branch folding together with edge and PHI repair.
                replacements.apply(function);
            }

          public:
            explicit Solver(Function& f)
                : function(f),
                  postorder(Analysis::AM.get<Analysis::CFG>(f)->postorder),
                  blocks(f.blocks.rbegin()->first + 1),
                  values(f.getMaxReg() + 1),
                  users(values.size())
            {
                for (size_t i = 0; i < postorder.size(); ++i) blocks[postorder[i]].rank = i;
                for (auto [type, reg] : f.funcDef->argRegs)
                {
                    if (type == DataType::PTR) pointerArgs.push_back(reg);
                    values[reg->getRegNum()] = type == DataType::PTR ? Value{Value::Address, reg} : Value::varying();
                }
                for (auto [id, block] : f.blocks) indexBlock(*block);
            }

            void run()
            {
                schedule(0);
                // In reverse postorder, forward edges arrive before their
                // join. A switch-shaped cascade pays for one PHI scan, not
                // one full scan per incoming edge. Backedges still requeue it.
                while (!ready.empty() || !work.empty())
                {
                    if (!work.empty())
                    {
                        auto [id, inst] = work.front();
                        work.pop_front();
                        visit(id, inst);
                    }
                    else
                    {
                        auto id = postorder[ready.top()];
                        ready.pop();
                        scan(id);
                    }
                }
                rewrite();
            }
        };
    }  // namespace

    void SCCPPass::runOnFunction(Function& function)
    {
        if (!function.blocks.empty()) Solver(function).run();
    }
}  // namespace ME
