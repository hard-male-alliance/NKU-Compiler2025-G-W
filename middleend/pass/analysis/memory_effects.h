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
    // “地址没变”和“地址里的数没变”是两个问题。例如：
    //     while (...) { sum += source[0]; target[0] = next; }
    // 即使 source、target 的名字不同，调用者也可能给二者传同一个数组。
    // 两种写法指向同一片内存，称为别名（alias）。这份分析负责回答第二个问题。
    class MemoryEffects
    {
      public:
        // 读写相容后，还要区分两种情况：有的指令在任意路径上都能提前求值，
        // 有的必须等到确认原程序会执行它。例如 count 为 0 时不能尝试读 source[index]。
        enum class Execution
        {
            AnyPath,
            OriginalPath
        };
        using MovableOperations = std::unordered_map<Instruction*, Execution>;

        explicit MemoryEffects(const Module& module);
        MovableOperations findMovableOperations(const NaturalLoop& loop) const;

      private:
        // 一个地址由“哪个对象”和“该对象的第几个元素”组成。
        // 四种来源依次是：来源未知、当前栈帧的局部对象、全局对象、第几个形参。
        // 形参用位置标识，跨函数时才能把“读第 2 个参数”换成“读这次传入的数组”。
        using Object = std::variant<std::monostate, const AllocaInst*, const GlobalOperand*, size_t>;
        struct Location
        {
            Object                 object;
            std::optional<int64_t> element;  // 位置未知时，可能访问该对象的任意元素。
        };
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
