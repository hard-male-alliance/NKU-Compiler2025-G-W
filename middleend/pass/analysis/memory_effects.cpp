#include <middleend/pass/analysis/memory_effects.h>
#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>

namespace ME::Analysis
{
    namespace
    {
        // SysY 的 int 和 float 数组都按 4 字节元素展开。维度为空表示一个标量。
        size_t elementCount(const std::vector<int>& dimensions)
        {
            size_t count = 1;
            for (int dimension : dimensions) count *= dimension;
            return count;
        }

        // 只把无环、仅做普通计算的叶函数当作随时可调用的函数。
        // 例如 square(value) 很安全，36 / divisor 则需要保留原来的执行条件。
        bool ordinaryCalculation(const Instruction* instruction)
        {
            switch (instruction->opcode)
            {
                case Operator::BR_COND:
                case Operator::BR_UNCOND:
                case Operator::PHI:
                case Operator::RET: return true;
                case Operator::DIV:
                case Operator::MOD:
                case Operator::FPTOSI: return false;
                default: return isScalarOperation(instruction);
            }
        }
    }  // namespace

    // 一次只看一个函数。虚拟寄存器在不同函数里可以同名，因此每进一个函数
    // 都要从它自己的形参开始建立地址表。全局对象则在整个模块中共用同一个名字。
    class MemoryEffects::AddressBook
    {
        std::unordered_map<Operand*, Location> locations;
        std::unordered_map<Operand*, int>      offsets;

        std::optional<int> fixedOffset(Operand* value) const
        {
            if (value->getType() == OperandType::IMMEI32) return static_cast<ImmeI32Operand*>(value)->value;
            const std::unordered_map<Operand*, int>::const_iterator found = offsets.find(value);
            if (found != offsets.end()) return found->second;
            return std::nullopt;
        }

      public:
        explicit AddressBook(const Function& function)
        {
            const std::vector<std::pair<DataType, Operand*>>& parameters = function.funcDef->argRegs;
            for (size_t position = 0; position < parameters.size(); ++position)
                if (parameters[position].first == DataType::PTR)
                    locations.emplace(parameters[position].second, Location{position, 0});
        }

        Location lookup(Operand* address) const
        {
            if (address->getType() == OperandType::GLOBAL) return {static_cast<GlobalOperand*>(address), 0};
            const std::unordered_map<Operand*, Location>::const_iterator found = locations.find(address);
            if (found != locations.end()) return found->second;
            return {};
        }

        void record(const AllocaInst& allocation) { locations.emplace(allocation.res, Location{&allocation, 0}); }

        void record(const ArithmeticInst& calculation)
        {
            // 三列矩阵的 matrix[1][2] 在前端写成偏移 1 * 3 + 2，指向第 5 格。
            // 这里仅在地址表中记下该偏移，原程序的算术指令和寄存器都保持原样。
            if (calculation.dt != DataType::I32) return;
            const std::optional<int> left  = fixedOffset(calculation.lhs);
            const std::optional<int> right = fixedOffset(calculation.rhs);
            if (left && right) offsets.emplace(calculation.res, calculateInteger(calculation.opcode, *left, *right));
        }

        void record(const GEPInst& calculation)
        {
            // getelementptr 只计算地址。前端先把多维下标展平，所以连续两次
            // 偏移 +3 和 +2 仍然指向原数组，最终位置为 5。变量下标也保留数组身份。
            Location           location = lookup(calculation.basePtr);
            std::optional<int> displacement;
            if (calculation.dims.empty() && calculation.idxs.size() == 1 &&
                (calculation.dt == DataType::I32 || calculation.dt == DataType::F32))
                displacement = fixedOffset(calculation.idxs.front());
            if (location.element && displacement)
                *location.element += *displacement;
            else
                location.element.reset();
            locations.emplace(calculation.res, location);
        }

        Location cell(Operand* address, DataType type) const
        {
            Location location = lookup(address);
            if (type != DataType::I32 && type != DataType::F32) location.element.reset();
            return location;
        }

        // 运行库的输入输出次数可观察。getarray 还会改写传入数组，putarray 则读取数组。
        // 对外部接口采用 lib/sylib.h 与前端发出的内建指令契约；用户函数始终分析函数体。
        Access externalCall(const CallInst& call) const
        {
            const std::string& name = call.funcName;
            Access             access;
            access.interactsWithEnvironment = true;
            if (name == "getint" || name == "getch" || name == "getfloat" || name == "putint" || name == "putch" ||
                name == "putfloat" || name == "_sysy_starttime" || name == "_sysy_stoptime")
                return access;
            if (name == "getarray" || name == "getfarray")
                access.writes.push_back({lookup(call.args[0].second).object, std::nullopt});
            else if (name == "putarray" || name == "putfarray")
                access.reads.push_back({lookup(call.args[1].second).object, std::nullopt});
            else if (name == "llvm.memset.p0.i64" || name == "llvm.memmove.p0.p0.i64")
            {
                // 整块清零和拷贝会影响多个元素。最后一个参数表示是否是易变访问。
                access.interactsWithEnvironment = call.args.back().second != getImmeI32Operand(0);
                access.writes.push_back({lookup(call.args[0].second).object, std::nullopt});
                if (name == "llvm.memmove.p0.p0.i64")
                    access.reads.push_back({lookup(call.args[1].second).object, std::nullopt});
            }
            else
            {
                // 其余外部接口（包括栈恢复、陷阱）按可能观察和修改任意内存处理。
                access.reads.push_back({});
                access.writes.push_back({});
            }
            return access;
        }
    };

    // 函数摘要（function summary）只记录调用者能观察到什么。
    // 函数内部即使写了自己的临时数组，返回后调用者也看不到那块私有栈空间。
    // 对每个对象记录一次“从未见过 → 只访问一个确定位置 → 可能访问多个位置”的变化。
    // 例如循环体调用 first(table) 只读 table[0]，写 table[1] 仍能把 first 移出循环。
    struct MemoryEffects::FunctionSummary
    {
        struct CallSite
        {
            FunctionSummary*      caller;
            Access*               effects;
            std::vector<Location> arguments;
        };
        using Footprint = std::unordered_map<Object, std::optional<int64_t>>;
        std::vector<CallSite> callers;
        Footprint             reads;
        Footprint             writes;
        bool                  interactsWithEnvironment = false;
        bool                  safeToSpeculate          = true;
        bool                  pending                  = false;

        static bool includeLocation(Footprint& footprint, const Location& location)
        {
            if (std::holds_alternative<const AllocaInst*>(location.object)) return false;
            const std::pair<Footprint::iterator, bool> insertion =
                footprint.try_emplace(location.object, location.element);
            if (insertion.second) return true;
            std::optional<int64_t>& known = insertion.first->second;
            if (!known || known == location.element) return false;
            known.reset();
            return true;
        }

        bool include(const Access& access)
        {
            bool changed = access.interactsWithEnvironment && !interactsWithEnvironment;
            interactsWithEnvironment |= access.interactsWithEnvironment;
            for (const Location& location : access.reads) changed |= includeLocation(reads, location);
            for (const Location& location : access.writes) changed |= includeLocation(writes, location);
            return changed;
        }

        Access atCall(const CallSite& call) const
        {
            // 若 readFirst(source) 只读第 0 个形参，那么 readFirst(table) 就只读 table。
            // 全局变量在两边指的是同一对象，不需要通过实参翻译。
            Access access;
            access.interactsWithEnvironment = interactsWithEnvironment;
            access.safeToSpeculate          = safeToSpeculate;
            for (const Footprint::value_type& read : reads) access.reads.push_back(actualLocation(read, call));
            for (const Footprint::value_type& write : writes) access.writes.push_back(actualLocation(write, call));
            return access;
        }

        static Location actualLocation(const Footprint::value_type& reference, const CallSite& call)
        {
            const size_t* parameter = std::get_if<size_t>(&reference.first);
            if (!parameter) return {reference.first, reference.second};
            // 传给函数的也可能是子数组。假如该行从第 6 格开始，函数访问行内
            // 第 2 格，调用者看到的就是第 8 格。任意一项未知，就保留整个对象。
            Location actual = call.arguments.at(*parameter);
            if (actual.element && reference.second)
                *actual.element += *reference.second;
            else
                actual.element.reset();
            return actual;
        }
    };

    MemoryEffects::MemoryEffects(const Module& module)
    {
        std::unordered_map<const GlobalOperand*, size_t> globalSizes;
        for (const GlbVarDeclInst* global : module.globalVars)
            globalSizes.emplace(getGlobalOperand(global->name), elementCount(global->initList.arrayDims));

        // 先给每个函数留好位置，调用者、被调用者的出现顺序就无关紧要。
        std::unordered_map<std::string, FunctionSummary> summaries;
        for (const Function* function : module.functions) summaries.try_emplace(function->funcDef->funcName);
        std::vector<FunctionSummary*> pending;
        for (Function* function : module.functions)
        {
            FunctionSummary&        summary = summaries.at(function->funcDef->funcName);
            AddressBook             addresses(*function);
            const ControlFlowGraph& graph = *analysisManager.get<ControlFlowGraph>(*function);
            // 循环可能永远执行下去。即使没有读写内存，也要在原来确定会调用它的路径上才允许提前计算。
            summary.safeToSpeculate = !graph.hasReachableCycle;
            for (std::vector<size_t>::const_reverse_iterator position = graph.postorder.rbegin();
                position != graph.postorder.rend();
                ++position)
            {
                for (Instruction* instruction : function->blocks.at(*position)->insts)
                {
                    if (!ordinaryCalculation(instruction)) summary.safeToSpeculate = false;
                    if (instruction->opcode == Operator::ALLOCA)
                        addresses.record(*static_cast<AllocaInst*>(instruction));
                    else if (instruction->opcode == Operator::ADD || instruction->opcode == Operator::SUB ||
                             instruction->opcode == Operator::MUL)
                        addresses.record(*static_cast<ArithmeticInst*>(instruction));
                    else if (instruction->opcode == Operator::GETELEMENTPTR)
                        addresses.record(*static_cast<GEPInst*>(instruction));
                    else if (instruction->opcode == Operator::LOAD)
                    {
                        const LoadInst& load   = *static_cast<LoadInst*>(instruction);
                        const Location  cell   = addresses.cell(load.ptr, load.dt);
                        Access&         access = accesses[instruction];
                        access.reads.push_back(cell);
                        // 只有确定对象存在、下标也落在界内，才允许在本来跳过读取的路径求值。
                        // 形参数组长度由调用者掌握，采用循环入口的实际条件保护读取。
                        size_t length = 0;
                        if (std::holds_alternative<const AllocaInst*>(cell.object))
                        {
                            const AllocaInst* local = std::get<const AllocaInst*>(cell.object);
                            if (!local->elementCount) length = elementCount(local->dims);
                        }
                        if (std::holds_alternative<const GlobalOperand*>(cell.object))
                            length = globalSizes[std::get<const GlobalOperand*>(cell.object)];
                        access.safeToSpeculate =
                            cell.element && *cell.element >= 0 && static_cast<size_t>(*cell.element) < length;
                        summary.include(access);
                    }
                    else if (instruction->opcode == Operator::STORE)
                    {
                        const StoreInst& store  = *static_cast<StoreInst*>(instruction);
                        Access&          access = accesses[instruction];
                        access.writes.push_back(addresses.cell(store.ptr, store.dt));
                        summary.include(access);
                    }
                    else if (instruction->opcode == Operator::CALL)
                    {
                        const CallInst& call   = *static_cast<CallInst*>(instruction);
                        Access&         access = accesses[instruction];
                        std::unordered_map<std::string, FunctionSummary>::iterator callee =
                            summaries.find(call.funcName);
                        if (callee == summaries.end())
                        {
                            access = addresses.externalCall(call);
                            summary.include(access);
                            continue;
                        }
                        FunctionSummary::CallSite site{&summary, &access, {}};
                        for (const std::pair<DataType, Operand*>& argument : call.args)
                            site.arguments.push_back(
                                argument.first == DataType::PTR ? addresses.lookup(argument.second) : Location{});
                        callee->second.callers.push_back(std::move(site));
                    }
                }
            }
            summary.pending = true;
            pending.push_back(&summary);
        }

        // 反向传递影响：若 change 写全局变量，调用它的 wrapper 也可能写同一个变量。
        // 每个对象只会从尚未发现，变成单一位置，再合并为任意位置。变化时才通知调用者，
        // 直到没有新事实为止。这叫到达不动点（fixed point），相互递归也适用。
        while (!pending.empty())
        {
            FunctionSummary* callee = pending.back();
            pending.pop_back();
            callee->pending = false;
            for (const FunctionSummary::CallSite& call : callee->callers)
            {
                *call.effects = callee->atCall(call);
                if (call.caller->include(*call.effects) && !call.caller->pending)
                {
                    call.caller->pending = true;
                    pending.push_back(call.caller);
                }
            }
        }
    }

    // 每个循环分别统计读取和写入。若有一万个不同的数组元素，逐对比较要近亿次；
    // 按对象和元素记账后，每条指令只需查自己相关的那几项。
    class MemoryEffects::AccessCounts
    {
        struct ObjectCounts
        {
            size_t                              total      = 0;
            size_t                              anyElement = 0;
            std::unordered_map<int64_t, size_t> byElement;
        };
        std::unordered_map<Object, ObjectCounts> byObject;
        size_t                                   total      = 0;
        size_t                                   unknown    = 0;
        size_t                                   globals    = 0;
        size_t                                   parameters = 0;

      public:
        void record(const Location& location)
        {
            ++total;
            if (std::holds_alternative<std::monostate>(location.object))
            {
                ++unknown;
                return;
            }
            if (std::holds_alternative<const GlobalOperand*>(location.object)) ++globals;
            if (std::holds_alternative<size_t>(location.object)) ++parameters;
            ObjectCounts& counts = byObject[location.object];
            ++counts.total;
            if (location.element)
                ++counts.byElement[*location.element];
            else
                ++counts.anyElement;
        }

        size_t overlapping(const Location& location) const
        {
            if (std::holds_alternative<std::monostate>(location.object)) return total;
            const std::unordered_map<Object, ObjectCounts>::const_iterator found = byObject.find(location.object);
            const ObjectCounts* same = found == byObject.end() ? nullptr : &found->second;

            // 本函数的局部对象彼此独立。形参却可能指向另一个形参，甚至指向某个全局数组。
            // 先计入这些“其他对象”，同一参数名要留到下面按下标精确统计。
            size_t count = unknown;
            if (std::holds_alternative<const GlobalOperand*>(location.object)) count += parameters;
            if (std::holds_alternative<size_t>(location.object))
                count += globals + parameters - (same ? same->total : 0);
            if (!same) return count;
            if (!location.element) return count + same->total;

            // 同一数组的 table[1] 与 table[2] 分开统计；table[index] 可能碰到二者中的任意一个。
            const std::unordered_map<int64_t, size_t>::const_iterator exact = same->byElement.find(*location.element);
            return count + same->anyElement + (exact == same->byElement.end() ? 0 : exact->second);
        }
    };

    MemoryEffects::MovableOperations MemoryEffects::findMovableOperations(const NaturalLoop& loop) const
    {
        AccessCounts                                        reads;
        AccessCounts                                        writes;
        std::vector<std::pair<Instruction*, const Access*>> operations;
        for (Block* block : loop.members)
            for (Instruction* instruction : block->insts)
            {
                const std::unordered_map<const Instruction*, Access>::const_iterator found = accesses.find(instruction);
                if (found == accesses.end()) continue;
                const Access& access = found->second;
                for (const Location& location : access.reads) reads.record(location);
                for (const Location& location : access.writes) writes.record(location);
                operations.emplace_back(instruction, &access);
            }

        MovableOperations candidates;
        for (const std::pair<Instruction*, const Access*>& operation : operations)
        {
            Instruction*  instruction = operation.first;
            const Access& access      = *operation.second;
            if (access.interactsWithEnvironment) continue;
            if (instruction->opcode == Operator::STORE)
            {
                // 若一个格子在整圈里只有这条写指令访问，那么每次都给它写同一个值，
                // 等价于首次进入时写一次。计数中的 1 正是这条写指令自己。
                const Location& destination = access.writes.front();
                if (reads.overlapping(destination) == 0 && writes.overlapping(destination) == 1)
                    candidates.emplace(instruction, Execution::OriginalPath);
                continue;
            }
            // 读操作和只读函数要求它们观察的每个对象在一整圈内都保持稳定。
            // 返回值相同也不能合并输出、计时、改写数组等可被外界观察到的动作。
            if (!access.writes.empty() || !resultOf(instruction)) continue;
            if (std::any_of(access.reads.begin(), access.reads.end(), [&](const Location& location) -> bool {
                    return writes.overlapping(location) != 0;
                }))
                continue;
            candidates.emplace(instruction, access.safeToSpeculate ? Execution::AnyPath : Execution::OriginalPath);
        }
        return candidates;
    }
}  // namespace ME::Analysis
