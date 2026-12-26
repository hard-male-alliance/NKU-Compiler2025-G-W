#ifndef __MIDDLEEND_MODULE_IR_INSTRUCTION_H__
#define __MIDDLEEND_MODULE_IR_INSTRUCTION_H__

#include <middleend/ir_defs.h>
#include <middleend/ir_visitor.h>
#include <middleend/module/ir_operand.h>
#include <frontend/ast/ast_defs.h>
#include <string>
#include <vector>
#include <utility>

#define ENABLE_IRINST_COMMENT

namespace ME
{ /*
   * 本文件定义了LLVM IR的指令类，在完成Lab3-2中间代码生成时，你的一个工作重点就是
   * 根据AST构建这些指令实例。
   * 你可以根据需要自行添加成员变量和函数，辅助你完成实验。
   */
    // Lab4 反过来读：拿一行 .ll，找到它的指令类，再看优化器会用到哪些字段。
    //   第一次：看 AllocaInst → StoreInst → LoadInst → ArithmeticInst → RetInst，对照 straight。
    //   第二次：加上 IcmpInst → BrCondInst → BrUncondInst → PhiInst，对照 choose。
    // 各类的 toString 把字段排成 .ll 的一行，实现在 ir_instruction.cpp。accept 用来把工作
    // 交给访问者（visitor），例如打印器。读优化时先看 opcode 和字段，再看
    // middleend/pass/instruction_operands.h 如何统一访问不同类中的输入。
    class Instruction : public Visitable, public InsVisitable
    {
      public:
        Operator opcode;

      public:
#ifndef ENABLE_IRINST_COMMENT
        Instruction(Operator op, const std::string& c = "") : opcode(op) {}
        void        setComment(const std::string& c) {}
        std::string getComment() const
        {
            if (comment.empty()) return "";
            return " ; " + comment;
        }
#else
        std::string comment;
        Instruction(Operator op, const std::string& c = "") : opcode(op), comment(c) {}
        void        setComment(const std::string& c) { comment = c; }
        std::string getComment() const { return ""; }
#endif
        virtual ~Instruction() = default;

      public:
        virtual std::string toString() const                     = 0;
        virtual void        accept(Visitor& visitor) override    = 0;
        virtual void        accept(InsVisitor& visitor) override = 0;

        virtual bool isTerminator() const = 0;
    };

    // straight：%reg_2 = load i32, ptr %reg_1。ptr 指向一格内存，res 是此刻读到的值的名字。
    // 即使稍后向同一个地址写入了别的数，已经读出的 %reg_2 仍表示原来那个数。
    class LoadInst : public Instruction
    {
      public:
        DataType dt;
        Operand* ptr;
        Operand* res;

      public:
        LoadInst(DataType t, Operand* p, Operand* d, const std::string& c = "")
            : Instruction(Operator::LOAD, c), dt(t), ptr(p), res(d)
        {}
        ~LoadInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // store i32 4, ptr %reg_1。构造时参数按“类型、写入的值、目的地址”排列。
    // 写入会改变之后的读取，指令自身只消费 val 和 ptr 这两个输入。
    class StoreInst : public Instruction
    {
      public:
        DataType dt;
        Operand* ptr;
        Operand* val;

      public:
        StoreInst(DataType t, Operand* v, Operand* p, const std::string& c = "")
            : Instruction(Operator::STORE, c), dt(t), ptr(p), val(v)
        {}
        ~StoreInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // %reg_3 = add i32 %reg_2, 3：opcode 是 ADD，dt 是 I32，
    // 两个输入 lhs、rhs 分别是 %reg_2、3，结果 res 是 %reg_3。优化往往只替换其中一个输入。
    class ArithmeticInst : public Instruction
    {
      public:
        DataType dt;
        Operand* lhs;
        Operand* rhs;
        Operand* res;

      public:
        ArithmeticInst(Operator op, DataType t, Operand* l, Operand* r, Operand* d, const std::string& c = "")
            : Instruction(op, c), dt(t), lhs(l), rhs(r), res(d)
        {}
        ~ArithmeticInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // choose：%reg_5 = icmp ne i32 %reg_1, 0。cond 是比较方式（这里 ne 即“不等于”），
    // dt 描述参与比较的两个整数。比较结果只有真、假两种，用一位整数 i1 表示，供 br 使用。
    class IcmpInst : public Instruction
    {
      public:
        DataType dt;
        ICmpOp   cond;
        Operand* lhs;
        Operand* rhs;
        Operand* res;

      public:
        IcmpInst(DataType t, ICmpOp c, Operand* l, Operand* r, Operand* res)
            : Instruction(Operator::ICMP), dt(t), cond(c), lhs(l), rhs(r), res(res)
        {}
        ~IcmpInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    class FcmpInst : public Instruction
    {
      public:
        DataType dt;
        FCmpOp   cond;
        Operand* lhs;
        Operand* rhs;
        Operand* res;

      public:
        FcmpInst(DataType t, FCmpOp c, Operand* l, Operand* r, Operand* res)
            : Instruction(Operator::FCMP), dt(t), cond(c), lhs(l), rhs(r), res(res)
        {}
        ~FcmpInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // %reg_1 = alloca i32：为一个整数分配栈空间（stack slot），结果 %reg_1 是它的地址。
    // 与它对照：alloca [3 x i32] 用 dims 记固定形状；alloca i32, i32 %n 用 elementCount
    // 记元素个数。memory_to_register.cpp 的 findCandidates 从入口块里挑允许的标量类型，
    // 要求 dims 为空、elementCount 为空。这三个例子里只有 alloca i32 满足分配形式的要求。
    class AllocaInst : public Instruction
    {
      public:
        DataType         dt;
        Operand*         res;
        std::vector<int> dims;
        Operand*         elementCount = nullptr;

      public:
        AllocaInst(DataType t, Operand* r, std::vector<int> d = {}, const std::string& c = "")
            : Instruction(Operator::ALLOCA, c), dt(t), res(r), dims(std::move(d))
        {}
        ~AllocaInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // br i1 %reg_5, label %Block2, label %Block3：读 cond 的值，真走 trueTar，假走 falseTar。
    // 和 IcmpInst 的 cond 区分开：比较指令保存“怎样比”，跳转指令拿到的是“比完的结果”。
    class BrCondInst : public Instruction
    {
      public:
        Operand* cond;
        Operand* trueTar;
        Operand* falseTar;

      public:
        BrCondInst(Operand* c, Operand* t, Operand* f, const std::string& cm = "")
            : Instruction(Operator::BR_COND, cm), cond(c), trueTar(t), falseTar(f)
        {}
        ~BrCondInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return true; }
    };

    // br label %Block3：直接转去指定块。块号相邻只是打印顺序，连接两个块的是这条跳转。
    class BrUncondInst : public Instruction
    {
      public:
        Operand* target;

      public:
        BrUncondInst(Operand* t, const std::string& c = "") : Instruction(Operator::BR_UNCOND, c), target(t) {}
        ~BrUncondInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return true; }
    };

    class GlbVarDeclInst : public Instruction
    {
      public:
        DataType         dt;
        std::string      name;
        Operand*         init;
        FE::AST::VarAttr initList;

      public:
        GlbVarDeclInst(DataType t, const std::string& n, Operand* i = nullptr)
            : Instruction(Operator::GLOBAL_VAR), dt(t), name(n), init(i)
        {}
        GlbVarDeclInst(DataType t, const std::string& n, FE::AST::VarAttr il)
            : Instruction(Operator::GLOBAL_VAR), dt(t), name(n), init(nullptr), initList(il)
        {}
        ~GlbVarDeclInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // %r = call i32 @choose(i32 1)：在调用处，args 是按顺序传入的 (类型, 实际值)。
    // 到函数定义处，FuncDefInst::argRegs 给收到的值取局部名字。内存分析按对应位置联系二者。
    // call void @putint(i32 %r) 只打印，没有结果名。看调用能否删除或移动，还要看它做了什么。
    class CallInst : public Instruction
    {
      public:
        DataType    retType;
        std::string funcName;

        using argType = DataType;
        using argOp   = Operand*;
        using argPair = std::pair<argType, argOp>;
        using argList = std::vector<argPair>;
        argList  args;
        Operand* res;

      public:
        CallInst(DataType rt, const std::string& fn, Operand* r = nullptr, const std::string& c = "")
            : Instruction(Operator::CALL, c), retType(rt), funcName(fn), args({}), res(r)
        {}
        CallInst(DataType rt, const std::string& fn, argList a, Operand* r = nullptr, const std::string& c = "")
            : Instruction(Operator::CALL, c), retType(rt), funcName(fn), args(a), res(r)
        {}
        ~CallInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // ret i32 %reg_3 把已经存在的数返回给调用者。这里 res 是一个使用处（use），
    // 所以替换 %reg_3 时也要更新 ret。ret void 的 res 为空。
    class RetInst : public Instruction
    {
      public:
        DataType rt;
        Operand* res;

      public:
        RetInst(DataType t, Operand* r = nullptr, const std::string& c = "")
            : Instruction(Operator::RET, c), rt(t), res(r)
        {}
        ~RetInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return true; }
    };

    class FuncDeclInst : public Instruction
    {
      public:
        DataType              retType;
        std::string           funcName;
        std::vector<DataType> argTypes;
        bool                  isVarArg;

      public:
        FuncDeclInst(DataType rt, const std::string& fn, std::vector<DataType> at = {}, bool is_va = false,
            const std::string& c = "")
            : Instruction(Operator::FUNCDECL, c), retType(rt), funcName(fn), argTypes(at), isVarArg(is_va)
        {}
        ~FuncDeclInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    class FuncDefInst : public Instruction
    {
      public:
        DataType    retType;
        std::string funcName;

        using argType = DataType;
        using argOp   = Operand*;
        using argPair = std::pair<argType, argOp>;
        using argList = std::vector<argPair>;
        argList argRegs;

      public:
        FuncDefInst(DataType rt, const std::string& fn, argList ar = {}, const std::string& c = "")
            : Instruction(Operator::FUNCDEF, c), retType(rt), funcName(fn), argRegs(ar)
        {}
        ~FuncDefInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // 取元素地址（getelementptr，GEP）：例如 %p = getelementptr i32, ptr %base, i32 %i
    // 从 basePtr 出发，按 dt 指定的元素大小走 %i 个位置，得到 &base[i]。idxType 是下标的类型。
    // 用相同输入和类型算同一地址，且前一次计算必经时，可以复用它的结果。
    // 能否共用经它读取的数，还取决于中间有没有人写这格。
    class GEPInst : public Instruction
    {
      public:
        DataType              dt;
        DataType              idxType;
        Operand*              basePtr;
        Operand*              res;
        std::vector<int>      dims;
        std::vector<Operand*> idxs;

      public:
        GEPInst(
            DataType t, DataType it, Operand* bp, Operand* r, std::vector<int> d = {}, std::vector<Operand*> is = {})
            : Instruction(Operator::GETELEMENTPTR), dt(t), idxType(it), basePtr(bp), res(r), dims(d), idxs(is)
        {}
        ~GEPInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // 下面三类转换都读 src、定义 dest。依次是有符号整数转浮点、浮点转有符号整数、
    // 零扩展（zero extension，例如把 i1 的真补成 i32 的 1）。结果名在此叫 dest。
    class SI2FPInst : public Instruction
    {
      public:
        Operand* src;
        Operand* dest;

      public:
        SI2FPInst(Operand* s, Operand* d) : Instruction(Operator::SITOFP), src(s), dest(d) {}
        ~SI2FPInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    class FP2SIInst : public Instruction
    {
      public:
        Operand* src;
        Operand* dest;

      public:
        FP2SIInst(Operand* s, Operand* d) : Instruction(Operator::FPTOSI), src(s), dest(d) {}
        ~FP2SIInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    class ZextInst : public Instruction
    {
      public:
        DataType from;
        DataType to;
        Operand* src;
        Operand* dest;

      public:
        ZextInst(DataType f, DataType t, Operand* s, Operand* d)
            : Instruction(Operator::ZEXT), from(f), to(t), src(s), dest(d)
        {}
        ~ZextInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }

        virtual bool isTerminator() const override { return false; }
    };

    // 合流指令（φ，phi）：刚从哪个块跳过来，就取哪一项。对照 choose 的 Block3：
    //   %reg_11 = phi i32 [ 1, %Block1 ], [ 2, %Block2 ]
    // IR 格式为 [值, 前驱标签]；为了按来路查值，incomingVals 反过来存成“前驱标签 → 值”。
    // 因此读打印结果时认准标签，方括号的排列顺序可以变化。每次到达只取一项，沿回边进入
    // 循环头也是如此。同一块开头的多条 φ 同时按来路取值，彼此都从来路取得更新前的输入。
    class PhiInst : public Instruction
    {
      public:
        DataType dt;
        Operand* res;

        using ValOp   = Operand*;
        using LabelOp = Operand*;
        std::map<LabelOp, ValOp> incomingVals;  // label -> value

      public:
        PhiInst(DataType t, Operand* r, const std::string& c = "")
            : Instruction(Operator::PHI, c), dt(t), res(r), incomingVals({})
        {}
        ~PhiInst() override = default;

      public:
        virtual std::string toString() const override;
        virtual void        accept(Visitor& visitor) override { visitor.visit(*this); }
        virtual void        accept(InsVisitor& visitor) override { visitor.visit(*this); }
        void                addIncoming(ValOp v, LabelOp l)
        {
            // 一个前驱标签对应一个确定的值。即使条件跳转的两个目标恰好相同，
            // 从同一个块到这里在本框架中也只登记一项，见 ControlFlowGraph::build。
            auto it = incomingVals.find(l);
            if (it != incomingVals.end())
            {
                ASSERT(it->second == v && "Inconsistent phi incoming value for the same label");
            }
            incomingVals[l] = v;
        }

        virtual bool isTerminator() const override { return false; }
    };
}  // namespace ME

#endif  // __MIDDLEEND_MODULE_IR_INSTRUCTION_H__
