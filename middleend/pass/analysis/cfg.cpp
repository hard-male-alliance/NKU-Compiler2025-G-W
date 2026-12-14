#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>

namespace ME::Analysis
{
    template <class Marks, class Finish>
    static void walk(const std::vector<std::vector<size_t>>& graph, size_t root, Marks& seen, Finish finish)
    {
        if (seen[root]) return;
        seen[root] = true;
        std::vector<std::pair<size_t, size_t>> stack{{root, 0}};
        while (!stack.empty())
        {
            auto& [id, next] = stack.back();
            if (next == graph[id].size())
            {
                finish(id);
                stack.pop_back();
                continue;
            }
            auto child = graph[id][next++];
            if (seen[child]) continue;
            seen[child] = true;
            stack.emplace_back(child, 0);
        }
    }

    void CFG::build(Function& function)
    {
        func           = &function;
        id2block       = function.blocks;
        const size_t n = id2block.empty() ? 0 : id2block.rbegin()->first + 1;
        G.assign(n, {});
        invG.assign(n, {});
        G_id.assign(n, {});
        invG_id.assign(n, {});

        for (auto& item : id2block)
        {
            auto  id    = item.first;
            auto* block = item.second;
            auto& insts = block->insts;
            auto  term  = std::find_if(insts.begin(), insts.end(), [](auto* inst) { return inst->isTerminator(); });
            if (term == insts.end()) continue;
            forEachTarget(*term, [&](Operand* target) {
                size_t next = labelId(target);
                auto   it   = id2block.find(next);
                if (it == id2block.end()) return;
                // PHIs have one incoming slot per predecessor, even for coincident targets.
                if (!G_id[id].empty() && G_id[id].back() == next) return;
                G[id].push_back(it->second);
                G_id[id].push_back(next);
                invG[next].push_back(block);
                invG_id[next].push_back(id);
            });
        }

        postorder.clear();
        if (!id2block.count(0)) return;
        std::vector<bool> seen(n);
        walk(G_id, 0, seen, [&](size_t id) { postorder.push_back(id); });
    }

    void CFG::buildFromBlock(size_t blockId, std::map<size_t, bool>& visited)
    {
        if (id2block.count(blockId)) walk(G_id, blockId, visited, [](size_t) {});
    }

    std::vector<std::vector<int>> CFG::graph() const
    {
        std::vector<std::vector<int>> result;
        result.reserve(G_id.size());
        for (const auto& edges : G_id) result.emplace_back(edges.begin(), edges.end());
        return result;
    }

    template <>
    CFG* Manager::get<CFG>(Function& func)
    {
        return getOrBuild<CFG>(func, func);
    }
}  // namespace ME::Analysis
