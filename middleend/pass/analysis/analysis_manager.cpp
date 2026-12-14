#include <middleend/pass/analysis/analysis_manager.h>

namespace ME::Analysis
{
    Manager& AM = Manager::getInstance();

    Manager& Manager::getInstance()
    {
        static Manager instance;
        return instance;
    }

    void Manager::invalidate(Function& func) { analysisCache.erase(&func); }
}  // namespace ME::Analysis
