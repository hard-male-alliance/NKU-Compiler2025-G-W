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

    // 分析（analysis）回答关于函数的问题，优化才去修改函数。
    // 例如，变量重命名和公共子表达式删除都要问“到这里一定会经过哪几个块？”
    // 两者之间只要跳转关系没变，就能共用同一棵支配树。
    class AnalysisManager
    {
        // 每个函数一行、每种分析一列。空指针表示这一列尚未计算。
        // 两种结果都有确定的类型，销毁一行时 unique_ptr 会分别调用正确的析构函数。
        struct FunctionAnalyses
        {
            std::unique_ptr<ControlFlowGraph>     controlFlowGraph;
            std::unique_ptr<DominanceInformation> dominanceInformation;
        };
        std::unordered_map<Function*, FunctionAnalyses> cache;

      public:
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

    extern AnalysisManager analysisManager;
}  // namespace ME::Analysis

#endif
