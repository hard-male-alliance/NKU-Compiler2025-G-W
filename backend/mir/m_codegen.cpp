#include <backend/mir/m_codegen.h>
#include <algorithm>

namespace BE
{
    void MCodeGen::emitELF(const char* attributes, const Targeting::TargetInstrAdapter& isa)
    {
        out_ << attributes << "\n\t.text\n";
        for (auto* func : module_->functions)
        {
            cur_func_ = func;
            out_ << "\n\t.globl\t" << func->name << "\n\t.type\t" << func->name << ", %function\n"
                 << "\t.p2align 2\n"
                 << func->name << ":\n";
            emitBlocks(*func, isa);
            out_ << "\t.size\t" << func->name << ", .-" << func->name << '\n';
        }
        emitGlobals();
        out_ << "\t.section .note.GNU-stack,\"\",%progbits\n";
    }

    void MCodeGen::emitGlobals()
    {
        for (auto* data : module_->globals)
        {
            const auto& init  = data->initVals;
            const auto  width = data->type->getDataWidth();
            int64_t     size  = width;
            for (int d : data->dims) size *= d;
            const bool zero = std::all_of(init.begin(), init.end(), [](int word) { return !word; });
            out_ << (zero ? "\t.bss\n" : "\t.data\n") << "\t.globl\t" << data->name << "\n\t.type\t" << data->name
                 << ", %object\n"
                 << "\t.balign\t" << (data->isScalar() ? width : 16) << "\n"
                 << data->name << ":\n";

            int64_t pending = 0;
            for (int word : init)
            {
                if (!word)
                {
                    pending += width;
                    continue;
                }
                if (pending) out_ << "\t.zero\t" << pending << '\n';
                pending = 0;
                out_ << (width == 4 ? "\t.word\t" : "\t.quad\t") << word << '\n';
            }
            pending += size - static_cast<int64_t>(init.size()) * width;
            if (pending) out_ << "\t.zero\t" << pending << '\n';
            out_ << "\t.size\t" << data->name << ", " << size << '\n';
        }
    }

    void MCodeGen::printPseudoMove(MoveInst* inst)
    {
        out_ << "MOVE ";
        printOperand(inst->dest);
        out_ << ", ";
        printOperand(inst->src);

        if (inst->comment.empty()) return;
        out_ << "\t# " << inst->comment;
    }

}  // namespace BE
