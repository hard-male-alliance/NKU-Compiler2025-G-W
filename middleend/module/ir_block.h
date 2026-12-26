#ifndef __MIDDLEEND_MODULE_IR_BLOCK_H__
#define __MIDDLEEND_MODULE_IR_BLOCK_H__

#include <middleend/module/ir_instruction.h>
#include <deque>

#define ENABLE_IRBLOCK_COMMENT

namespace ME
{
    // 基本块（basic block）是一段中间代码。程序从块首进入，顺序执行到第一条终结指令
    // （terminator）：br 转去另一个块或跳回自己，ret 把控制权还给调用者。
    // 在有合流指令（φ，phi）的块中，先按刚刚走过的来路选好所有 φ 的输入，再执行普通指令。
    // 因此插 φ 用 insertFront；若要在离开时更新循环变量，就把加法插到末尾跳转的前面。
    class Block : public Visitable
    {
      public:
        // 双端队列（deque）两头都能插入。块拥有其中的指令对象：删除指令时释放它，
        // 移动指令时仅把指针从旧块移至新块。对照 pass/instruction_operands.h 的 eraseInstructionsIf。
        std::deque<Instruction*> insts;
        size_t                   blockId;

      public:
#ifndef ENABLE_IRBLOCK_COMMENT
        Block(size_t id = 0, const std::string& c = "") : blockId(id) {}
        void        setComment(const std::string& c) {}
        std::string getComment() const { return ""; }
#else
        std::string comment;
        Block(size_t id = 0, const std::string& c = "") : blockId(id), comment(c) {}
        void        setComment(const std::string& c) { comment = c; }
        std::string getComment() const
        {
            if (comment.empty()) return "";
            return " ; " + comment;
        }
#endif
        ~Block();

      public:
        virtual void accept(Visitor& visitor) override { visitor.visit(*this); }

        void insertFront(Instruction* inst);
        void insertBack(Instruction* inst);
        void insert(Instruction* inst) { insertBack(inst); }
    };
}  // namespace ME

#endif  // __MIDDLEEND_MODULE_IR_BLOCK_H__
