#pragma once
#include "plan_model.h"
#include <vector>

namespace pv {

// Generate actionable index recommendations from an analyzed plan.
// Avoids naive single-column suggestions; understands covering indexes,
// composite ordering (equality → range → include), and ORDER BY/GROUP BY.
std::vector<IndexRecommendation> generate_index_recommendations(
    const AnalysisResult& result);

} // namespace pv
