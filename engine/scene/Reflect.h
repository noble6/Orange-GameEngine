#pragma once

#include <nlohmann/json.hpp>
#include <cmath>
#include <string>

#include "engine/core/Math.h"

namespace orange {

using Json = nlohmann::json;

enum class FieldKind {
    Default,
    Color,
    Mesh,
    Material,
    Texture,
    ScriptFile,
    AnimationGraph,
    TerrainFile,
    Thing,  // A prefab, a model or a mesh.
    Sound,
    Rig,
    Clip,
    Bone,
};

// Editor hints for one reflected field. Serialization only uses the name and the value.
struct FieldInfo {
    float min = 0.0f;
    float max = 0.0f;
    float speed = 0.05f;
    FieldKind kind = FieldKind::Default;
    const char* tip = nullptr;
    const char* const* enumNames = nullptr;
    int enumCount = 0;
};

inline FieldInfo range(float lo, float hi, float speed = 0.05f, const char* tip = nullptr) {
    FieldInfo f;
    f.min = lo;
    f.max = hi;
    f.speed = speed;
    f.tip = tip;
    return f;
}

inline FieldInfo tooltip(const char* tip) {
    FieldInfo f;
    f.tip = tip;
    return f;
}

inline FieldInfo kind(FieldKind k, const char* tip = nullptr) {
    FieldInfo f;
    f.kind = k;
    f.tip = tip;
    return f;
}

template <int N>
FieldInfo choice(const char* const (&names)[N], const char* tip = nullptr) {
    FieldInfo f;
    f.enumNames = names;
    f.enumCount = N;
    f.tip = tip;
    return f;
}

// One reflect() per component drives saving, loading, the inspector and script access.
struct JsonWriter {
    Json& out;
    void field(const char* n, const bool& v, const FieldInfo& = {}) { out[n] = v; }
    void field(const char* n, const float& v, const FieldInfo& = {}) { out[n] = v; }
    void field(const char* n, const std::string& v, const FieldInfo& = {}) { out[n] = v; }
    void field(const char* n, const int& v, const FieldInfo& f = {}) {
        if (f.enumNames != nullptr && v >= 0 && v < f.enumCount) {
            out[n] = f.enumNames[v];
        } else {
            out[n] = v;
        }
    }
    void field(const char* n, const Vec3& v, const FieldInfo& = {}) { out[n] = {v.x, v.y, v.z}; }
    void field(const char* n, const Vec4& v, const FieldInfo& = {}) { out[n] = {v.x, v.y, v.z, v.w}; }
    void field(const char* n, const Quat& v, const FieldInfo& = {}) { out[n] = {v.x, v.y, v.z, v.w}; }
};

struct JsonReader {
    const Json& in;
    const Json* find(const char* n) const {
        const auto it = in.find(n);
        return it != in.end() ? &*it : nullptr;
    }
    static bool numbers(const Json* j, std::size_t count) {
        if (j == nullptr || !j->is_array() || j->size() < count) {
            return false;
        }
        for (const Json& v : *j) {
            if (!v.is_number()) {
                return false;
            }
        }
        return true;
    }
    void field(const char* n, bool& v, const FieldInfo& = {}) {
        if (const Json* j = find(n); j != nullptr && j->is_boolean()) v = j->get<bool>();
    }
    void field(const char* n, float& v, const FieldInfo& = {}) {
        if (const Json* j = find(n); j != nullptr && j->is_number()) v = j->get<float>();
    }
    void field(const char* n, std::string& v, const FieldInfo& = {}) {
        if (const Json* j = find(n); j != nullptr && j->is_string()) v = j->get<std::string>();
    }
    void field(const char* n, int& v, const FieldInfo& f = {}) {
        const Json* j = find(n);
        if (j == nullptr) return;
        if (j->is_number()) {
            const int raw = j->get<int>();
            if (f.enumNames == nullptr || (raw >= 0 && raw < f.enumCount)) v = raw;
        } else if (j->is_string() && f.enumNames != nullptr) {
            const std::string s = j->get<std::string>();
            for (int i = 0; i < f.enumCount; ++i) {
                if (s == f.enumNames[i]) v = i;
            }
        }
    }
    void field(const char* n, Vec3& v, const FieldInfo& = {}) {
        if (const Json* j = find(n); numbers(j, 3)) v = Vec3{(*j)[0], (*j)[1], (*j)[2]};
    }
    void field(const char* n, Vec4& v, const FieldInfo& = {}) {
        if (const Json* j = find(n); numbers(j, 4)) v = Vec4{(*j)[0], (*j)[1], (*j)[2], (*j)[3]};
    }
    void field(const char* n, Quat& v, const FieldInfo& = {}) {
        const Json* j = find(n);
        if (!numbers(j, 4)) return;
        v = Quat{(*j)[0], (*j)[1], (*j)[2], (*j)[3]};
        // Renormalizing good values would change their last digit on every load.
        if (std::fabs(v.x * v.x + v.y * v.y + v.z * v.z + v.w * v.w - 1.0f) > 1e-5f) v = normalized(v);
    }
};

}  // namespace orange
