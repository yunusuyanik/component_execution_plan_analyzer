#include "plan_model.h"
#include <algorithm>
#include <cctype>

namespace pv {

// ============================================================
// AccessType helpers
// ============================================================

AccessType parse_access_type(const std::string& s) {
    // MySQL returns lowercase access_type strings
    std::string lower;
    lower.reserve(s.size());
    for (char c : s) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (lower == "system")           return AccessType::SYSTEM;
    if (lower == "const")            return AccessType::CONST;
    if (lower == "eq_ref")           return AccessType::EQ_REF;
    if (lower == "ref")              return AccessType::REF;
    if (lower == "fulltext")         return AccessType::FULLTEXT;
    if (lower == "ref_or_null")      return AccessType::REF_OR_NULL;
    if (lower == "index_merge")      return AccessType::INDEX_MERGE;
    if (lower == "unique_subquery")  return AccessType::UNIQUE_SUBQUERY;
    if (lower == "index_subquery")   return AccessType::INDEX_SUBQUERY;
    if (lower == "range")            return AccessType::RANGE;
    if (lower == "index")            return AccessType::INDEX;
    if (lower == "all")              return AccessType::ALL;
    return AccessType::UNKNOWN;
}

const char* access_type_name(AccessType t) {
    switch (t) {
        case AccessType::SYSTEM:          return "system";
        case AccessType::CONST:           return "const";
        case AccessType::EQ_REF:          return "eq_ref";
        case AccessType::REF:             return "ref";
        case AccessType::FULLTEXT:        return "fulltext";
        case AccessType::REF_OR_NULL:     return "ref_or_null";
        case AccessType::INDEX_MERGE:     return "index_merge";
        case AccessType::UNIQUE_SUBQUERY: return "unique_subquery";
        case AccessType::INDEX_SUBQUERY:  return "index_subquery";
        case AccessType::RANGE:           return "range";
        case AccessType::INDEX:           return "index";
        case AccessType::ALL:             return "ALL";
        default:                          return "?";
    }
}

// ============================================================
// NodeType helpers
// ============================================================

const char* node_type_name(NodeType t) {
    switch (t) {
        case NodeType::TABLE:        return "Table";
        case NodeType::NESTED_LOOP:  return "Nested Loop Join";
        case NodeType::HASH_JOIN:    return "Hash Join";
        case NodeType::SORT:         return "Sort";
        case NodeType::GROUP_BY:     return "Group By";
        case NodeType::DISTINCT:     return "Distinct";
        case NodeType::MATERIALIZE:  return "Materialize";
        case NodeType::FILTER:       return "Filter";
        case NodeType::UNION:        return "Union";
        case NodeType::UNION_RESULT: return "Union Result";
        case NodeType::SUBQUERY:     return "Subquery";
        case NodeType::WINDOW:       return "Window";
        case NodeType::LIMIT:        return "Limit";
        case NodeType::ROOT:         return "Query Block";
        default:                     return "Unknown";
    }
}

// ============================================================
// Warning helpers
// ============================================================

const char* warn_severity_symbol(WarnSeverity s) {
    switch (s) {
        case WarnSeverity::CRITICAL: return "✗";
        case WarnSeverity::WARNING:  return "⚠";
        case WarnSeverity::INFO:     return "ℹ";
        default:                     return "·";
    }
}

const char* warn_severity_ansi(WarnSeverity s) {
    switch (s) {
        case WarnSeverity::CRITICAL: return "\033[1;31m";  // bold red
        case WarnSeverity::WARNING:  return "\033[1;33m";  // bold yellow
        case WarnSeverity::INFO:     return "\033[36m";    // cyan
        default:                     return "\033[0m";
    }
}

const char* warn_severity_name(WarnSeverity s) {
    switch (s) {
        case WarnSeverity::CRITICAL: return "CRITICAL";
        case WarnSeverity::WARNING:  return "WARNING";
        case WarnSeverity::INFO:     return "INFO";
        default:                     return "?";
    }
}

// ============================================================
// IndexConfidence helpers
// ============================================================

const char* confidence_name(IndexConfidence c) {
    switch (c) {
        case IndexConfidence::HIGH:   return "HIGH";
        case IndexConfidence::MEDIUM: return "MEDIUM";
        case IndexConfidence::LOW:    return "LOW";
        default:                      return "?";
    }
}

} // namespace pv
