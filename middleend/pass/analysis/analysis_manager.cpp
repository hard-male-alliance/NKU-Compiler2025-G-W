#include <middleend/pass/analysis/dominance_information.h>

namespace ME::Analysis
{
    AnalysisManager analysisManager;

    template <>
    ControlFlowGraph* AnalysisManager::get<ControlFlowGraph>(Function& function)
    {
        std::unique_ptr<ControlFlowGraph>& graph = cache[&function].controlFlowGraph;
        if (!graph)
        {
            graph = std::make_unique<ControlFlowGraph>();
            graph->build(function);
        }
        return graph.get();
    }

    template <>
    DominanceInformation* AnalysisManager::get<DominanceInformation>(Function& function)
    {
        // 按需计算：只查可达性的优化只需建图。第一次询问支配关系时再利用这张图。
        std::unique_ptr<DominanceInformation>& dominance = cache[&function].dominanceInformation;
        if (!dominance)
        {
            dominance = std::make_unique<DominanceInformation>();
            dominance->build(*get<ControlFlowGraph>(function));
        }
        return dominance.get();
    }

    // 函数析构时也要清理：另一个新函数可能恰好分配到相同的内存地址。
    void AnalysisManager::invalidate(Function& function) { cache.erase(&function); }
}  // namespace ME::Analysis
