#include <backend/isel/direct_isel.h>
#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>
#include <transfer.h>
#include <cmath>

namespace BE
{
    using D    = ME::DataType;
    using Op   = ME::Operator;
    using Kind = ME::OperandType;

    DataType* DirectISel::type(D dt)
    {
        switch (dt)
        {
            case D::I1:
            case D::I8:
            case D::I32: return I32;
            case D::PTR:
            case D::I64: return I64;
            case D::F32: return F32;
            case D::DOUBLE: return F64;
            case D::VOID: return nullptr;
            default: ERROR("Unknown IR type %d", static_cast<int>(dt));
        }
    }

    static int bits(ME::Operand* op)
    {
        if (op->getType() == Kind::IMMEF32) return FLOAT_TO_INT_BITS(static_cast<ME::ImmeF32Operand*>(op)->value);
        ASSERT(op->getType() == Kind::IMMEI32);
        return static_cast<ME::ImmeI32Operand*>(op)->value;
    }

    void DirectISel::run() { visit(*ir); }

    void DirectISel::visit(ME::Module& module)
    {
        for (auto* decl : module.globalVars) visit(*decl);
        for (auto* function : module.functions) visit(*function);
    }

    void DirectISel::visit(ME::GlbVarDeclInst& inst)
    {
        auto* data = new GlobalVariable(type(inst.dt), inst.name);
        output->globals.push_back(data);
        data->dims = inst.initList.arrayDims;
        if (inst.init && bits(inst.init)) data->initVals.push_back(bits(inst.init));

        // The implicit tail belongs in .zero/.bss, even for huge arrays.
        const auto& init = inst.initList.initList;
        auto        word = [&](size_t i) {
            return inst.dt == D::F32 ? FLOAT_TO_INT_BITS(init[i].getFloat()) : init[i].getInt();
        };
        size_t n = init.size();
        while (n && word(n - 1) == 0) --n;
        data->initVals.reserve(n);
        for (size_t i = 0; i < n; ++i) data->initVals.push_back(word(i));
    }

    DirectISel::Binding& DirectISel::binding(ME::Operand* op)
    {
        const auto id = op->getRegNum();
        if (id >= bindings.size()) bindings.resize(id + 1);
        return bindings[id];
    }

    Register DirectISel::reg(ME::Operand* op, DataType* dt)
    {
        auto& r = binding(op).reg;
        if (!r.dt) r = getVReg(dt);
        ASSERT(r.dt == dt);
        return r;
    }

    // Constant GEP chains stay symbolic until a load, store or escaping
    // address needs them. A local object therefore has no live pointer just
    // because its alloca is in the entry block.
    Address DirectISel::location(ME::Operand* ptr)
    {
        int64_t offset = 0;
        while (ptr->getType() == Kind::REG)
        {
            auto& info = binding(ptr);
            if (!info.base) break;
            offset += info.offset;
            ptr = info.base;
        }
        if (ptr->getType() == Kind::GLOBAL)
        {
            auto [it, fresh] = globals.try_emplace(ptr);
            if (fresh)
            {
                it->second = getVReg(I64);
                global(it->second, static_cast<ME::GlobalOperand*>(ptr)->name);
            }
            return {it->second, offset};
        }
        if (func->frameInfo.hasObject(ptr->getRegNum()))
            return {Register(), offset, static_cast<int>(ptr->getRegNum())};
        return {reg(ptr, I64), offset};
    }

    Register DirectISel::value(ME::Operand* op, DataType* dt)
    {
        if (op->getType() == Kind::REG || op->getType() == Kind::GLOBAL)
        {
            if (dt != I64) return reg(op, dt);
            auto addr = location(op);
            if (addr.frameIndex < 0 && !addr.offset) return addr.base;
            Register dst = getVReg(I64);
            address(dst, addr);
            return dst;
        }
        const auto raw = bits(op);
        if (abi == ABI::LP64D && dt->dt == DataType::Type::INT && !raw) return Register(0, dt);
        auto dst = getVReg(dt);
        constant(dst, raw);
        return dst;
    }

    void DirectISel::assign(Register dest, ME::Operand* src)
    {
        if (src->getType() == Kind::IMMEI32 || src->getType() == Kind::IMMEF32)
            constant(dest, bits(src));
        else
            copy(dest, value(src, dest.dt));
    }

    void DirectISel::visit(ME::Function& function)
    {
        func = new Function(function.funcDef->funcName);
        output->functions.push_back(func);
        bindings.clear();
        bindings.reserve(function.getMaxReg() + 1);
        edges.clear();

        // Know all outgoing stack requirements before selecting any dynamic
        // allocation. A call in a later block can require a larger argument area.
        ME::Analysis::ControlFlowGraph controlFlowGraph;
        controlFlowGraph.build(function);
        for (size_t blockNumber : controlFlowGraph.postorder) prepare(*function.blocks.at(blockNumber));

        for (auto [dt, op] : function.funcDef->argRegs)
        {
            func->params.push_back(reg(op, dt));
            func->usedParams.push_back(binding(op).uses != 0);
        }
        const std::vector<size_t>& postorder = controlFlowGraph.postorder;
        for (std::vector<size_t>::const_reverse_iterator block = postorder.rbegin(); block != postorder.rend(); ++block)
            visit(*function.blocks.at(*block));
    }

    void DirectISel::prepare(ME::Block& source)
    {
        func->blocks.emplace(source.blockId, new Block(source.blockId));
        for (auto* inst : source.insts)
        {
            ME::forEachUse(inst, [&](ME::Operand* op) {
                if (op->getType() == Kind::REG) ++binding(op).uses;
            });
            switch (inst->opcode)
            {
                case Op::ALLOCA: prepare(*static_cast<ME::AllocaInst*>(inst)); break;
                case Op::CALL: prepare(*static_cast<ME::CallInst*>(inst)); break;
                case Op::GETELEMENTPTR: prepare(*static_cast<ME::GEPInst*>(inst)); break;
                case Op::PHI: addPhi(source.blockId, *static_cast<ME::PhiInst*>(inst)); break;
                default: break;
            }
            if (inst->isTerminator()) break;
        }
    }

    void DirectISel::prepare(ME::AllocaInst& inst)
    {
        if (inst.elementCount)
        {
            func->hasDynamicStack = true;
            return;
        }
        const auto width = type(inst.dt)->getDataWidth();
        int64_t    bytes = width;
        for (int d : inst.dims) bytes *= d;
        func->frameInfo.createLocalObject(inst.res->getRegNum(), bytes, inst.dims.empty() ? width : 16);
    }

    void DirectISel::prepare(ME::CallInst& inst)
    {
        if (inst.args.size() <= ArgCursor::bankSize) return;
        ArgCursor args(abi);
        for (auto& arg : inst.args) args.next(type(arg.first));
        func->frameInfo.setParamAreaSize(args.bytes);
    }

    // Signed remainder can be negative, but divisibility by 2^k depends
    // only on the low k bits. Keep the actual remainder for every other use.
    static int divisibilityMask(const ME::ArithmeticInst& op, ME::Instruction* next)
    {
        if (!next || next->opcode != Op::ICMP || op.dt != D::I32 || op.rhs->getType() != Kind::IMMEI32) return -1;
        const auto& cmp = *static_cast<ME::IcmpInst*>(next);
        if (cmp.cond != ME::ICmpOp::EQ && cmp.cond != ME::ICmpOp::NE) return -1;
        auto* other = cmp.lhs == op.res ? cmp.rhs : cmp.rhs == op.res ? cmp.lhs : nullptr;
        if (!other || other->getType() != Kind::IMMEI32 || bits(other)) return -1;
        int64_t d = bits(op.rhs);
        if (d < 0) d = -d;
        return d && !(d & (d - 1)) ? static_cast<int>(d - 1) : -1;
    }

    bool DirectISel::selectArithmetic(ME::ArithmeticInst& op, ME::Instruction* next)
    {
        if (op.opcode == Op::MOD)
        {
            const auto mask = divisibilityMask(op, next);
            if (mask < 0 || binding(op.res).uses != 1) return false;
            ME::ArithmeticInst test(Op::BITAND, D::I32, op.lhs, getImmeI32Operand(mask), op.res);
            visit(test);
            return true;
        }
        // An exactly representable reciprocal gives the same real result
        // with a single rounding. Other floating divisors stay as divisions.
        if (op.dt != D::F32 || op.rhs->getType() != Kind::IMMEF32) return false;
        float divisor = static_cast<ME::ImmeF32Operand*>(op.rhs)->value;
        int   exponent;
        if (!std::isnormal(divisor) || std::abs(std::frexp(divisor, &exponent)) != 0.5f) return false;
        const auto factor = 1.0f / divisor;
        if (!std::isnormal(factor)) return false;
        ME::ArithmeticInst product(Op::FMUL, D::F32, op.lhs, getImmeF32Operand(factor), op.res);
        visit(product);
        return true;
    }

    void DirectISel::visit(ME::Block& source)
    {
        block = func->blocks.at(source.blockId);
        globals.clear();
        fused             = nullptr;
        const auto& insts = source.insts;
        if (insts.size() >= 2 && insts.back()->opcode == Op::BR_COND)
        {
            auto* cmp  = insts[insts.size() - 2];
            auto* cond = static_cast<ME::BrCondInst*>(insts.back())->cond;
            if ((cmp->opcode == Op::ICMP || cmp->opcode == Op::FCMP) && ME::resultOf(cmp) == cond &&
                binding(cond).uses == 1)
                fused = cmp;
        }
        for (size_t i = 0; i < insts.size(); ++i)
        {
            auto* inst = insts[i];
            if (inst == fused) continue;
            if (inst->opcode == Op::MOD || inst->opcode == Op::FDIV)
            {
                auto* next = i + 1 < insts.size() ? insts[i + 1] : nullptr;
                if (selectArithmetic(*static_cast<ME::ArithmeticInst*>(inst), next)) continue;
            }
            apply(*this, *inst);
            if (inst->isTerminator()) break;
        }
    }

    void DirectISel::visit(ME::LoadInst& inst) { load(reg(inst.res, inst.dt), location(inst.ptr)); }

    void DirectISel::visit(ME::StoreInst& inst)
    {
        auto src = value(inst.val, inst.dt);
        store(src, location(inst.ptr));
    }

    void DirectISel::visit(ME::AllocaInst& inst)
    {
        if (!inst.elementCount) return;
        allocate(reg(inst.res, I64), value(inst.elementCount, I32), type(inst.dt)->getDataWidth());
    }

    void DirectISel::prepare(ME::GEPInst& inst)
    {
        int64_t stride = type(inst.dt)->getDataWidth();
        for (int d : inst.dims) stride *= d;
        int64_t delta = 0;
        for (size_t i = 0; i < inst.idxs.size(); ++i)
        {
            auto* index = inst.idxs[i];
            if (index->getType() != Kind::IMMEI32) return;
            delta += bits(index) * stride;
            if (i < inst.dims.size()) stride /= inst.dims[i];
        }
        auto& info  = binding(inst.res);
        info.base   = inst.basePtr;
        info.offset = delta;
    }

    void DirectISel::visit(ME::GEPInst& inst)
    {
        if (binding(inst.res).base) return;
        auto    base   = value(inst.basePtr, I64);
        int64_t stride = type(inst.dt)->getDataWidth();
        for (int d : inst.dims) stride *= d;
        for (size_t i = 0; i < inst.idxs.size(); ++i)
        {
            auto* index = inst.idxs[i];
            auto  dest  = i + 1 == inst.idxs.size() ? reg(inst.res, I64) : getVReg(I64);
            if (index->getType() == Kind::IMMEI32)
                address(dest, {base, bits(index) * stride});
            else
                indexed(dest, base, value(index, inst.idxType), stride);
            base = dest;
            if (i < inst.dims.size()) stride /= inst.dims[i];
        }
    }

    void DirectISel::visit(ME::CallInst& inst)
    {
        const auto& name = inst.funcName;
        if (name == "llvm.trap") return trap();
        if (name == "llvm.stacksave") return saveStack(reg(inst.res, I64));
        if (name == "llvm.stackrestore") return restoreStack(value(inst.args.front().second, I64));
        if (name == "llvm.memset.p0.i64") return selectCall(inst, "memset", 3);
        if (name == "llvm.memmove.p0.p0.i64") return selectCall(inst, "memmove", 3);
        selectCall(inst, name, inst.args.size());
    }

    void DirectISel::selectCall(ME::CallInst& inst, const std::string& name, size_t count)
    {
        // Stack stores precede fixed-register moves, keeping ABI registers
        // available during large-offset expansion. Ordinary calls need only
        // the register pass, with no temporary argument list.
        if (count > ArgCursor::bankSize)
        {
            ArgCursor stack(abi);
            for (size_t i = 0; i < count; ++i)
            {
                auto [dt, arg] = inst.args[i];
                auto loc       = stack.next(type(dt));
                if (loc.onStack()) outgoing(value(arg, dt), loc.offset);
            }
        }
        ArgCursor args(abi);
        for (size_t i = 0; i < count; ++i)
        {
            auto [dt, arg] = inst.args[i];
            auto loc       = args.next(type(dt));
            if (loc.onStack()) continue;
            if (loc.reg.dt == type(dt))
                assign(loc.reg, arg);
            else
                copy(loc.reg, value(arg, dt));
        }
        DataType* result = type(inst.retType);
        call(name, args.gprs, args.fprs, result);
        if (inst.res && binding(inst.res).uses) copy(reg(inst.res, result), ArgCursor(abi).next(result).reg);
    }

    void DirectISel::visit(ME::RetInst& inst)
    {
        auto* result = type(inst.rt);
        if (inst.res) assign(ArgCursor(abi).next(result).reg, inst.res);
        ret(result);
    }
}  // namespace BE
