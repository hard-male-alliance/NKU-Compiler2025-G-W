#ifndef __UTILS_DOM_ANALYZER_H__
#define __UTILS_DOM_ANALYZER_H__

#include <set>
#include <vector>

class DomAnalyzer
{
  public:
    std::vector<std::vector<int>> dom_tree;
    std::vector<std::set<int>>    dom_frontier;
    std::vector<int>              imm_dom;

    DomAnalyzer();

    // Vertices are indexed by block id. In reverse mode, supply the exits as roots.
    // Unreached blocks and children of the virtual root have imm_dom == -1.
    // Only reachable edges contribute to the frontier, including loop backedges.
    void solve(const std::vector<std::vector<int>>& graph, const std::vector<int>& entry_points, bool reverse = false);
    void clear();
};

#endif  // __UTILS_DOM_ANALYZER_H__
