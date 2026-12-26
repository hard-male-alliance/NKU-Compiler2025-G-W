#include <middleend/pass/analysis/dominance_information.h>

namespace ME::Analysis
{
    AnalysisManager analysisManager;

    template <>
    ControlFlowGraph* AnalysisManager::get<ControlFlowGraph>(Function& function)
    {
        // &function 取函数对象的地址作为键，[] 在首次查询时建一个空行。
        // 这里的 graph 是对这一行中某一格的引用；给它赋值，下次查表就能取到同一张图。
        std::unique_ptr<ControlFlowGraph>& graph = cache[&function].controlFlowGraph;
        if (!graph)
        {
            graph = std::make_unique<ControlFlowGraph>();
            graph->build(function);
        }
        return graph.get();  // get() 只借出指针；缓存仍持有并负责释放这张图。
    }

    template <>
    DominanceInformation* AnalysisManager::get<DominanceInformation>(Function& function)
    {
        // 按需计算：只查可达性的步骤只需建图。第一次询问支配关系时再利用这张图。
        // 下面 *get<ControlFlowGraph>(function) 取出同一行的图对象。无论先查哪一列，
        // 最终都由上一个 get 保证有图可用。
        std::unique_ptr<DominanceInformation>& dominance = cache[&function].dominanceInformation;
        if (!dominance)
        {
            dominance = std::make_unique<DominanceInformation>();
            dominance->build(*get<ControlFlowGraph>(function));
        }
        return dominance.get();
    }

    // 谁改图，谁负责通知。例：remove_unreachable_code.cpp 把条件跳转换成单向跳转后，
    // 先清缓存再求可达性，否则还会沿着刚删掉的边走。清掉一行后，此前借出的指针也随之失效。
    // 函数析构时也要清理：另一个新函数可能恰好分配到相同的内存地址。
    void AnalysisManager::invalidate(Function& function) { cache.erase(&function); }
}  // namespace ME::Analysis
