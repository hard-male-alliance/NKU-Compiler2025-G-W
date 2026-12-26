#ifndef SYSY_ANALYSIS_MANAGER_H
#define SYSY_ANALYSIS_MANAGER_H

#include <memory>
#include <unordered_map>

namespace ME
{
    class Function;
}

namespace ME::Analysis
{
    class ControlFlowGraph;
    class DominanceInformation;

    // 分析（analysis）回答关于函数的问题，优化再根据答案改写函数。例如 choose：
    //   控制流图（control-flow graph，CFG）回答“从块 1 下一步能去哪？” → 2 或 3。
    //   支配信息（dominance information）回答“从入口到 3 必经谁？” → 0、1 和 3 自己。
    //   先求前者才能求后者。内存提升和公共子表达式删除都要用后者，何时能共用？
    //
    // 看下方 cache（缓存）。只改加法的输入、用值替换 load，块和跳转关系仍旧相同。
    // 若把 1 → 3 这条直达边删掉，去 3 就得经过 2。连“必经谁”的答案也一起变了，
    // 所以 invalidate 一次清掉这一个函数的两份结果，下一次查询时按新图重算。
    class AnalysisManager
    {
        // 每个函数一行、每种分析一列。空指针表示这一列尚未计算。看 lab4_basics.sy：
        // straight 已做完公共子表达式删除，choose 刚做完第一次可达性清理时，缓存长这样：
        //   函数地址        controlFlowGraph     dominanceInformation
        //   &straight      已建图                已计算
        //   &choose        已建图                待计算
        // 唯一所有权指针（unique_ptr）负责保管结果，删除一行就自动释放这一行的对象。
        struct FunctionAnalyses
        {
            std::unique_ptr<ControlFlowGraph>     controlFlowGraph;
            std::unique_ptr<DominanceInformation> dominanceInformation;
        };
        std::unordered_map<Function*, FunctionAnalyses> cache;

      public:
        // 把 get<ControlFlowGraph>(f) 读作“要 f 的控制流图”。尖括号内传的是类型。
        // 下面两份 template <> 是模板特化（template specialization）：请求不同类型，
        // 分别走 .cpp 里对应的建图过程或支配分析过程，调用处直接拿到该类型的指针。
        template <typename Result>
        Result* get(Function& function);

        // 删除基本块或改写跳转后，旧图和由它算出的支配树一起失效。
        // get 返回的指针借自缓存，只能用到下一次 invalidate 为止。
        void invalidate(Function& function);
    };

    template <>
    ControlFlowGraph* AnalysisManager::get<ControlFlowGraph>(Function& function);

    template <>
    DominanceInformation* AnalysisManager::get<DominanceInformation>(Function& function);

    // extern 在这里声明名称，各个 .cpp 都使用 analysis_manager.cpp 中定义的同一份管理器。
    extern AnalysisManager analysisManager;
}  // namespace ME::Analysis

#endif
