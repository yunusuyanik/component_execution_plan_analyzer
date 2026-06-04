#pragma once
// Recursive JSON DOM — C++17 / GCC 11+ clean.
//
// THE PROBLEM the old design had:
//   using JsonArray  = std::vector<JsonValue>;
//   using JsonObject = std::unordered_map<std::string, JsonValue>;
//   struct JsonValue { std::variant<..., JsonArray, JsonObject> value; };
//
//   std::unordered_map<K,V> immediately instantiates pair<const K, V>
//   as its value_type.  That requires V (JsonValue) to be complete.
//   But JsonValue is still being defined — it's incomplete.
//   GCC 11's variant also probes is_copy_constructible on all alternatives,
//   which recurses into pair<const string, JsonValue> → same failure.
//
// THE FIX — break the recursive sizeof chain with unique_ptr:
//   unique_ptr<T>  has sizeof == sizeof(void*) regardless of T's completeness.
//   std::variant can store unique_ptr<IncompleteType> because unique_ptr<T>
//   is itself a fully complete object type.
//   JsonArray and JsonObject are defined BELOW JsonValue, where JsonValue
//   is already complete, so unordered_map<string, JsonValue> is safe there.

#include <variant>
#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <type_traits>
#include <cstdint>

namespace pv {

// ── Forward-declare recursive container structs ───────────────────────────────
// unique_ptr<T> is complete when T is only forward-declared.
// sizeof(unique_ptr<T>) == sizeof(void*) — no need for T's size.
struct JsonArray;   // fully defined after JsonValue below
struct JsonObject;  // fully defined after JsonValue below

// ── JsonValue ─────────────────────────────────────────────────────────────────

struct JsonValue {
    using Null   = std::monostate;
    using Bool   = bool;
    using Number = double;
    using String = std::string;
    using ArrPtr = std::unique_ptr<JsonArray>;   // complete: sizeof == ptr
    using ObjPtr = std::unique_ptr<JsonObject>;  // complete: sizeof == ptr

    // All six alternatives are complete types at this point:
    //   monostate, bool, double, string — trivially complete
    //   unique_ptr<JsonArray>           — complete (pointer wrapper, sizeof==ptr)
    //   unique_ptr<JsonObject>          — complete (pointer wrapper, sizeof==ptr)
    // GCC 11 variant probes is_copy_constructible/is_trivially_destructible etc.
    // on each alternative.  For unique_ptr these are evaluated without touching
    // the pointed-to type — no recursion into incomplete JsonArray/JsonObject.
    using Variant = std::variant<Null, Bool, Number, String, ArrPtr, ObjPtr>;

    Variant value;

    // ── Constructors (scalars — inlineable here) ──────────────────────────────

    JsonValue()                       : value(Null{}) {}
    explicit JsonValue(bool b)        : value(Bool{b}) {}
    explicit JsonValue(double d)      : value(Number{d}) {}
    explicit JsonValue(int64_t i)     : value(Number{static_cast<double>(i)}) {}
    explicit JsonValue(int i)         : value(Number{static_cast<double>(i)}) {}
    explicit JsonValue(const char* s) : value(String{s ? s : ""}) {}
    explicit JsonValue(std::string s) : value(std::move(s)) {}

    // Container constructors — defined below after JsonArray/JsonObject complete
    explicit JsonValue(ArrPtr a);
    explicit JsonValue(ObjPtr o);

    // Copy — deep-clone the heap containers; defined below
    JsonValue(const JsonValue& other);
    JsonValue& operator=(const JsonValue& other);

    // Move — trivially correct (just swaps the variant)
    JsonValue(JsonValue&&)            noexcept = default;
    JsonValue& operator=(JsonValue&&) noexcept = default;

    ~JsonValue() = default;

    // ── Type predicates ───────────────────────────────────────────────────────

    bool is_null()   const { return std::holds_alternative<Null>(value); }
    bool is_bool()   const { return std::holds_alternative<Bool>(value); }
    bool is_number() const { return std::holds_alternative<Number>(value); }
    bool is_string() const { return std::holds_alternative<String>(value); }
    bool is_array()  const { return std::holds_alternative<ArrPtr>(value); }
    bool is_object() const { return std::holds_alternative<ObjPtr>(value); }

    // ── Scalar accessors (no Array/Object needed — inlineable here) ───────────

    bool as_bool(bool def = false) const {
        if (auto* v = std::get_if<Bool>(&value))   return *v;
        if (auto* v = std::get_if<Number>(&value)) return *v != 0.0;
        return def;
    }

    double as_double(double def = 0.0) const {
        if (auto* v = std::get_if<Number>(&value)) return *v;
        if (auto* v = std::get_if<String>(&value)) {
            try { return std::stod(*v); } catch (...) {}
        }
        return def;
    }

    int64_t as_int(int64_t def = 0) const {
        return static_cast<int64_t>(as_double(static_cast<double>(def)));
    }

    const std::string& as_string() const {
        static const std::string empty;
        if (auto* v = std::get_if<String>(&value)) return *v;
        return empty;
    }

    // ── Composite accessors — defined below after Array/Object complete ────────

    const JsonArray*  as_array()  const;
          JsonArray*  as_array();
    const JsonObject* as_object() const;
          JsonObject* as_object();

    const JsonValue* get(const std::string& key) const;
    const JsonValue& operator[](const std::string& key) const;
    bool             has(const std::string& key) const;
    const JsonValue* path(const std::string& dotted) const;
};

// ── JsonArray / JsonObject — defined NOW, after JsonValue is complete ──────────
// unordered_map<string, JsonValue> is safe here: JsonValue is fully defined.

struct JsonArray : std::vector<JsonValue> {
    using std::vector<JsonValue>::vector;
};

struct JsonObject : std::unordered_map<std::string, JsonValue> {
    using std::unordered_map<std::string, JsonValue>::unordered_map;
};

// ── Method bodies that need complete JsonArray / JsonObject ───────────────────

inline JsonValue::JsonValue(ArrPtr a) : value(std::move(a)) {}
inline JsonValue::JsonValue(ObjPtr o) : value(std::move(o)) {}

// Deep copy: duplicate heap storage so each JsonValue owns its own tree.
inline JsonValue::JsonValue(const JsonValue& other) {
    std::visit([this](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, ArrPtr>) {
            value = v ? std::make_unique<JsonArray>(*v) : ArrPtr{};
        } else if constexpr (std::is_same_v<T, ObjPtr>) {
            value = v ? std::make_unique<JsonObject>(*v) : ObjPtr{};
        } else {
            value = v;
        }
    }, other.value);
}

inline JsonValue& JsonValue::operator=(const JsonValue& other) {
    if (this != &other) {
        JsonValue tmp(other);   // deep copy
        value = std::move(tmp.value);
    }
    return *this;
}

inline const JsonArray* JsonValue::as_array() const {
    auto* p = std::get_if<ArrPtr>(&value);
    return p ? p->get() : nullptr;
}
inline JsonArray* JsonValue::as_array() {
    auto* p = std::get_if<ArrPtr>(&value);
    return p ? p->get() : nullptr;
}
inline const JsonObject* JsonValue::as_object() const {
    auto* p = std::get_if<ObjPtr>(&value);
    return p ? p->get() : nullptr;
}
inline JsonObject* JsonValue::as_object() {
    auto* p = std::get_if<ObjPtr>(&value);
    return p ? p->get() : nullptr;
}

inline const JsonValue* JsonValue::get(const std::string& key) const {
    if (const auto* obj = as_object()) {
        auto it = obj->find(key);
        if (it != obj->end()) return &it->second;
    }
    return nullptr;
}

inline const JsonValue& JsonValue::operator[](const std::string& key) const {
    static const JsonValue null_val;
    if (const auto* p = get(key)) return *p;
    return null_val;
}

inline bool JsonValue::has(const std::string& key) const {
    return get(key) != nullptr;
}

inline const JsonValue* JsonValue::path(const std::string& dotted) const {
    const JsonValue* cur = this;
    std::string seg;
    for (char c : dotted) {
        if (c == '.') {
            cur = cur->get(seg);
            if (!cur) return nullptr;
            seg.clear();
        } else {
            seg += c;
        }
    }
    if (!seg.empty()) cur = cur->get(seg);
    return cur;
}

} // namespace pv
