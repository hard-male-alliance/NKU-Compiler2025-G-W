#include <middleend/pass/analysis/memory_effects.h>
#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>

namespace ME::Analysis
{
    // 读 examples/optimization.sy 时，可以把本文件当作三个问题来查：
    //   ① load 从哪一格读？AddressBook 沿着地址的计算过程找回原数组和下标。
    //   ② call 也算读吗？FunctionSummary 记录被调函数的行为，atCall 把读写的形参换成本次的实参。
    //   ③ 哪些写可能改变这个读数？findMovableOperations 用 AccessCounts 统计整个循环。
    // 本文件只分析，真正改动指令的位置见 ../loop_invariant_code_motion.cpp 的 LoopMotion::run。
    namespace
    {
        // SysY 的 int 和 float 数组都按 4 字节元素展开。维度为空表示一个标量。
        size_t elementCount(const std::vector<int>& dimensions)
        {
            size_t count = 1;
            for (int dimension : dimensions) count *= dimension;
            return count;
        }

        // 只把无环、仅做普通计算的叶函数（leaf function，即没有其他调用）当作随时可调用的函数。
        // 例如 return value * value; 只做乘法；36 / divisor 则可能除以零。这里检查每一条指令，
        // 连同整数取余、浮点转整数等有输入范围要求的操作一起筛出。分支本身只决定走哪条路。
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
        // 两张表分别回答“这个地址指向哪儿”和“这个整数一定是多少”。
        // 用 C 写成 i = 1 * 3; p = &a[i]; 前一句给 offsets[i] 填 3，后一句给 locations[p] 填 (a, 3)。
        // 这里用 i、p 代指中间代码里的寄存器；编译器只记能推算出的事实，无须运行程序。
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
            // 位置从 0 开始，所有形参都占位。例如 f(int n, int a[]) 的 a 对应 (形参 1, 0)。
            // 这个 0 相对传进来的起始地址；若传进一行，函数内的 a[0] 就是那一行的开头。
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
            return {};  // 连所属对象也未知，稍后 overlapping 会把所有读或写都算入。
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
            // optional 用作条件时问的是“有确定的数吗”。下标恰好为 0 也算确定；
            // reset() 才表示未知。例：values + position 从 (形参 0, 0) 变为 (形参 0, ?)。
            if (location.element && displacement)
                *location.element += *displacement;
            else
                location.element.reset();
            locations.emplace(calculation.res, location);
        }

        Location cell(Operand* address, DataType type) const
        {
            // 上面的偏移以一个 int 或 float 为单位。其他类型的读写可能跨格，只沿用所属对象。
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
                // 整块填充和拷贝会影响多个元素。最后一个参数表示是否是易变访问（volatile），
                // 即使结果一样，易变访问本身的执行也是外界可观察的动作。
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
    // 例如 first(table) 只读 table[0]，那么循环中写 table[1] 和这次调用就可以分开考虑。
    struct MemoryEffects::FunctionSummary
    {
        // 一处调用（call site）连接两种视角。若 f 调 g 两次，分别传 a 和 b，g 的 callers 有两项：
        // caller 都指向 f 的摘要，effects 分别指向 f 里两条 call 的记录，arguments 保存各自的实参位置。
        // 这样 g 多发现一处读时，既能补全两条 call 各自的记录，也能把影响沿调用关系传回 f。
        struct CallSite
        {
            FunctionSummary*      caller;
            Access*               effects;
            std::vector<Location> arguments;
        };
        // 每个对象在一张表里只占一项。以读表为例，依次读 a[2]、a[2]、a[5]、a[2]：
        //   查不到 a → 2 → 2 → ? → ?。问号表示“可能读任意格”，已包含再读 2 的情况。
        // 若第一次就读 a[i]（i 未知），直接从查不到 a 变成 ?。写表独立做同一套合并。
        using Footprint = std::unordered_map<Object, std::optional<int64_t>>;
        std::vector<CallSite> callers;
        Footprint             reads;
        Footprint             writes;
        bool                  interactsWithEnvironment = false;
        bool                  safeToSpeculate          = true;
        bool                  pending                  = false;

        static bool includeLocation(Footprint& footprint, const Location& location)
        {
            // 返回值回答“这次有没有新消息”。私有数组仍在本函数 accesses 里参与循环分析；
            // 这里只过滤要传给调用者的信息。try_emplace 的 second 告诉我们是否刚新建了表项。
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
            // 即使已经发现一处变化，仍要合并后面的每个位置。|= 会执行右侧的更新，再汇总布尔值。
            bool changed = access.interactsWithEnvironment && !interactsWithEnvironment;
            interactsWithEnvironment |= access.interactsWithEnvironment;
            for (const Location& location : access.reads) changed |= includeLocation(reads, location);
            for (const Location& location : access.writes) changed |= includeLocation(writes, location);
            return changed;
        }

        Access atCall(const CallSite& call) const
        {
            // twiceAt(values, position) 读 (形参 0, ?)，因为函数体内 position 要到运行时才知道。
            // 在 changingMemory 里，twiceAt(source, 0) 因而记作读 source[?]。这里替换的是地址，
            // 并未把常数 0 代回函数体重新分析。全局变量则在两边都代表同一个对象。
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
            // 传给函数的也可能是子数组。看 tests/lab4_test.py 的 two dimensional alias：
            // secondRow 把三列矩阵的 table[1] 传给 first，后者读 row[0]。偏移相加为 1 * 3 + 0 = 3，
            // 所以写 table[0][0]（偏移 0）和这次读无关，写 table[1][0] 就会改变读数。
            // 任意一项未知，就保留整个对象。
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
            // 从后往前读后序表，即逆后序（reverse postorder）。沿途先看定义再看它支配的普通使用点。
            // alloca、加减乘、getelementptr 准备地址信息；load、store、call 才在 accesses 中记读写。
            // 例如 p = &a[i] 只算出位置，直到 x = *p 才需要知道位置里存的数。
            for (std::vector<size_t>::const_reverse_iterator position = graph.postorder.rbegin();
                position != graph.postorder.rend();
                ++position)
            {
                for (Instruction* instruction : function->blocks.at(*position)->insts)
                {
                    // 只读与能推测执行是两件事：twiceAt 的 load 使整个函数需要保留执行条件，
                    // 即使没有人改写 values，也要等到确定会进入循环体，才可以提前做这次调用。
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
                        // length 默认 0 表示能证明有效的范围为空。这里判断的是这条 load；
                        // 外层 summary.safeToSpeculate 判断的是能否提前调用整个函数。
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
                        // 用户函数可能还没扫描完，甚至会调用自己。先在被调函数上登记“谁在等结果”。
                        // 普通整数实参也留一个空位，以便 actualLocation 按原形参编号直接查找地址。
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
        // pending 是待传播的工作表（worklist）。读写表中每个对象至多变化两次：新增、扩大到任意格。
        // 每个函数先入表一次，之后只在摘要变化时入表，直到没有新事实，即到达不动点（fixed point）。
        // 跟着 tests/lab4_test.py 的 recursive effects 看递归：change(left, right, depth) 直接写 right[0]，
        // 但递归时传的是 (right, left, depth-1)。第一次翻译把“写形参 1”变成“写形参 0”，
        // 摘要扩成两者都可能写；再交换一遍仍是这两个。每个函数的 pending 标志表示“已在工作表中”，
        // 弹出后立刻清掉，自己调用自己时就能再次入表，同时仍能避免一个函数重复排队。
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

    // 每个循环分别统计读取和写入。计数单位是分析记录：循环跑 9 轮，一条 store 仍只记 1 次。
    // 一万个读分别比对一万个写就要一亿次。按对象和元素记账后，每次只查相关的那几项。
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
            // 查询某一格，返回“这本账里有几条记录可能碰到它”。先按对象找，再在同一对象内按下标找。
            if (std::holds_alternative<std::monostate>(location.object)) return total;
            const std::unordered_map<Object, ObjectCounts>::const_iterator found = byObject.find(location.object);
            const ObjectCounts* same = found == byObject.end() ? nullptr : &found->second;

            // 本函数的局部对象彼此独立。形参却可能指向另一个形参，甚至指向某个全局数组。
            // 先计入这些“其他对象”：parameters 包括当前形参，故先减去 same->total，
            // 再在下面按下标精确加回。两个形参可能分别指向同一数组的不同起点，不能直接比较下标。
            size_t count = unknown;
            if (std::holds_alternative<const GlobalOperand*>(location.object)) count += parameters;
            if (std::holds_alternative<size_t>(location.object))
                count += globals + parameters - (same ? same->total : 0);
            if (!same) return count;
            if (!location.element) return count + same->total;

            // 同一数组的 table[1] 与 table[2] 分开统计；table[index] 可能碰到二者中的任意一个。
            // 例如写表里只有这三项：查 table[1] 得 1 + 1，查 table[3] 得 1 + 0，查 table[?] 得 3。
            const std::unordered_map<int64_t, size_t>::const_iterator exact = same->byElement.find(*location.element);
            return count + same->anyElement + (exact == same->byElement.end() ? 0 : exact->second);
        }
    };

    MemoryEffects::MovableOperations MemoryEffects::findMovableOperations(const NaturalLoop& loop) const
    {
        // 先看完整个循环再决定。循环末尾一次写，可能恰好改变下一轮开头的读。
        // 对照 examples/optimization.sy：此时普通局部标量已经提升为寄存器，? 代表下标未知。
        //   函数             load 直接读   call 经 twiceAt 读   store 写
        //   stableMemory     values[?]     values[?]            saved[0]   （独立局部数组）
        //   changingMemory   source[0]     source[?]            target[0]  （可能与 source 重叠）
        // 只数循环成员块。stableMemory 循环前给 saved[0] 置零、循环后读它，都在表外。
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
                // 对 saved[0] 查得 0 读、1 写（这条 store 自己），对 target[0] 则是 2 读、1 写。
                // 独占这一格才入选。还要由 LoopMotion 确认地址和值每轮相同，且首次进入就会写，
                // 才能把多次写变成一次。若循环执行零轮，连这一次写也要跳过。
                const Location& destination = access.writes.front();
                if (reads.overlapping(destination) == 0 && writes.overlapping(destination) == 1)
                    candidates.emplace(instruction, Execution::OriginalPath);
                continue;
            }
            // 读操作和只读函数要求它们观察的每一格在一整圈内都保持稳定。读写同一数组的不同格可以共存。
            // 返回值相同也不能合并输出、计时、改写数组等可被外界观察到的动作。
            // 对 values[?] 查写表得 0；对 source[0]、source[?] 各查得 1，因此后两次读取都留在循环内。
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
