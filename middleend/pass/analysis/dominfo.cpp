#include <middleend/pass/analysis/dominfo.h>

namespace ME::Analysis
{
    void DomInfo::build(CFG& cfg)
    {
        std::vector<int> stack;
        if (cfg.id2block.count(0)) stack.push_back(0);
        domAnalyzer->solve(cfg.graph(), stack);

        const auto& tree = getDomTree();
        first.assign(tree.size(), 0);
        last.assign(tree.size(), 0);
        size_t time = 0;
        while (!stack.empty())
        {
            int id = stack.back();
            if (first[id])
            {
                last[id] = time;
                stack.pop_back();
                continue;
            }
            first[id] = ++time;
            for (int child : tree[id]) stack.push_back(child);
        }
    }

    bool DomInfo::dominates(size_t a, size_t b) const
    {
        return a < first.size() && b < first.size() && first[a] && first[a] <= first[b] && first[b] <= last[a];
    }

    template <>
    DomInfo* Manager::get<DomInfo>(Function& func)
    {
        return getOrBuild<DomInfo>(func, *get<CFG>(func));
    }
}  // namespace ME::Analysis
