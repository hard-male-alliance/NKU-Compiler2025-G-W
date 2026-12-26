#ifndef SYSY_MEMORY_EFFECTS_H
#define SYSY_MEMORY_EFFECTS_H

#include <middleend/pass/analysis/natural_loop.h>
#include <middleend/module/ir_module.h>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <variant>

namespace ME::Analysis
{
    // “地址没变”和“地址里的数没变”是两个问题。看 examples/optimization.sy 的 changingMemory：
    //     sum = sum + source[0] + twiceAt(source, 0);
    //     target[0] = round;
    // main 把同一个数组传了两次，source[0] 和 target[0] 就是同一个格子的两个名字，
    // 称为别名（alias）。第一轮读 3、写 0，第二轮再读就是 0。看写入会影响谁，得看地址。
    //
    // 先读 .cpp 末尾的 findMovableOperations，看循环里的读和写怎样互相影响。
    // 再读构造函数，看它怎样把一条 call 也算作读写。结果交给 LoopMotion::earliestPlacement：
    // 这里查“内容可能被改写吗”，那边查“地址、实参和待写的值每轮相同吗，何时能执行”。
    class MemoryEffects
    {
      public:
        // 表里只有通过读写检查的候选。设输入已经备好，能否在原本会跳过它的路径上执行？
        // 这种提前求值叫推测执行（speculative execution）。例如循环次数为 0 时，
        // 已知有效的局部数组元素仍可读；调用者传来的下标可能越界，按这个下标读就需要原执行条件。
        enum class Execution
        {
            AnyPath,      // 操作本身可以推测执行。
            OriginalPath  // 还要证明：走到新位置时，原程序也一定会做这件事。
        };
        using MovableOperations = std::unordered_map<Instruction*, Execution>;

        explicit MemoryEffects(const Module& module);
        MovableOperations findMovableOperations(const NaturalLoop& loop) const;

      private:
        // 用“对象 + 从 0 开始的元素偏移”描述位置。variant 表示四选一，依次是：
        // 来源未知、这次函数调用创建的局部对象、全局对象、形参编号。optional 另记下标是否已知。
        // 例：saved[0] → (分配 saved 的 alloca, 0)；values[position] → (形参 0, ?)。
        // 后者仍知道从哪个形参取地址；若连来源都未知，就要考虑它与任意对象重叠。
        using Object = std::variant<std::monostate, const AllocaInst*, const GlobalOperand*, size_t>;
        struct Location
        {
            Object                 object;
            std::optional<int64_t> element;  // 位置未知时，可能访问该对象的任意元素。
        };
        // 一条指令一份记录。load 读一个位置，store 写一个位置，call 可能读写多个位置。
        // 读写数组、与外界交互、能否推测执行是三个问题。例：getint() 会消耗一次输入，
        // 而只做 36 / divisor 的函数读写表也为空，却可能因 divisor 为零而无法提前执行。
        struct Access
        {
            std::vector<Location> reads;
            std::vector<Location> writes;
            bool                  interactsWithEnvironment = false;
            bool                  safeToSpeculate          = false;
        };
        std::unordered_map<const Instruction*, Access> accesses;

        struct FunctionSummary;
        class AddressBook;
        class AccessCounts;
    };
}  // namespace ME::Analysis

#endif
