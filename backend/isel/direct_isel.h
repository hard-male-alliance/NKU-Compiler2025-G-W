#ifndef SYSY_BACKEND_DIRECT_ISEL_H
#define SYSY_BACKEND_DIRECT_ISEL_H

#include <backend/isel/calling_convention.h>
#include <backend/isel/isel_base.h>
#include <unordered_map>

namespace BE
{
    // Exactly one of a local frame index or a register supplies the base.
    struct Address
    {
        Register base;
        int64_t  offset     = 0;
        int      frameIndex = -1;
    };

    class DirectISel : public IRIselBase
    {
      public:
        DirectISel(ME::Module* ir, Module* output, ABI abi) : ir(ir), output(output), abi(abi) {}
        void run();

      protected:
        Function* func  = nullptr;
        Block*    block = nullptr;

        void             emit(MInstruction* inst) { block->insts.push_back(inst); }
        static DataType* type(ME::DataType dt);
        Register         reg(ME::Operand* op, DataType* dt);
        Register         value(ME::Operand* op, DataType* dt);
        Register         value(ME::Operand* op, ME::DataType dt) { return value(op, type(dt)); }
        Register         reg(ME::Operand* op, ME::DataType dt) { return reg(op, type(dt)); }

        // Targets also implement visit for ArithmeticInst, IcmpInst, FcmpInst,
        // FP2SIInst, SI2FPInst and ZextInst using reg(result) and value(input).
        virtual void constant(Register dst, int64_t bits)                                = 0;
        virtual void global(Register dst, const std::string& name)                       = 0;
        virtual void copy(Register dst, Register src)                                    = 0;
        virtual void address(Register dst, Address addr)                                 = 0;
        virtual void load(Register dst, Address addr)                                    = 0;
        virtual void store(Register src, Address addr)                                   = 0;
        virtual void indexed(Register dst, Register base, Register index, int64_t scale) = 0;
        virtual void allocate(Register dst, Register count, int width)                   = 0;
        virtual void saveStack(Register dst)                                             = 0;
        virtual void restoreStack(Register src)                                          = 0;
        virtual void trap()                                                              = 0;
        virtual void jump(uint32_t label)                                                = 0;
        // Emit both successors explicitly. A fused compare, if supplied, is
        // the sole producer of cond and has not been materialized.
        virtual void branch(ME::Operand* cond, ME::Instruction* cmp, uint32_t yes, uint32_t no) = 0;
        virtual void outgoing(Register src, int offset)                                         = 0;
        virtual void call(const std::string& name, int gprs, int fprs, DataType* result)        = 0;
        virtual void ret(DataType* result)                                                      = 0;

        using IRIselBase::visit;
        void visit(ME::Module& module) override;
        void visit(ME::Function& function) override;
        void visit(ME::Block& source) override;
        void visit(ME::GlbVarDeclInst& inst) override;
        void visit(ME::FuncDeclInst&) override {}
        void visit(ME::FuncDefInst&) override {}
        void visit(ME::LoadInst& inst) override;
        void visit(ME::StoreInst& inst) override;
        void visit(ME::AllocaInst& inst) override;
        void visit(ME::GEPInst& inst) override;
        void visit(ME::BrCondInst& inst) override;
        void visit(ME::BrUncondInst& inst) override;
        void visit(ME::CallInst& inst) override;
        void visit(ME::RetInst& inst) override;
        void visit(ME::PhiInst&) override {}

      private:
        struct Binding
        {
            Register     reg;
            size_t       uses   = 0;
            ME::Operand* base   = nullptr;
            int64_t      offset = 0;
        };
        struct Transfer
        {
            Register     dest;
            ME::Operand* src;
        };

        ME::Module*                                         ir;
        Module*                                             output;
        ABI                                                 abi;
        std::vector<Binding>                                bindings;
        std::unordered_map<ME::Operand*, Register>          globals;
        std::unordered_map<uint64_t, std::vector<Transfer>> edges;
        ME::Instruction*                                    fused = nullptr;

        Binding& binding(ME::Operand* op);
        void     prepare(ME::Block& source);
        void     prepare(ME::AllocaInst& inst);
        void     prepare(ME::CallInst& inst);
        void     prepare(ME::GEPInst& inst);
        bool     selectArithmetic(ME::ArithmeticInst& op, ME::Instruction* next);
        Address  location(ME::Operand* ptr);
        void     selectCall(ME::CallInst& inst, const std::string& name, size_t count);
        void     assign(Register dest, ME::Operand* src);
        void     addPhi(uint32_t to, ME::PhiInst& inst);
        uint32_t edge(uint32_t to, bool split);
        void     parallelCopy(const std::vector<Transfer>& transfers);
    };
}  // namespace BE

#endif
