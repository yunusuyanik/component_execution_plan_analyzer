#pragma once
#include <string>
#include <unordered_map>
#include <cstdint>

namespace pv {

struct TableMeta {
    std::string schema;
    int64_t     table_rows     = -1;
    int64_t     data_length    = -1;
    int64_t     avg_row_length = -1;
    int         index_count    = -1;   // non-PK indexes
    bool        available      = false;
};

using TableMetaMap = std::unordered_map<std::string, TableMeta>;

} // namespace pv
