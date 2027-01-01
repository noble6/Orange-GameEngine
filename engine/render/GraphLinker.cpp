#include "engine/render/GraphLinker.h"

#include <array>
#include <cstring>
#include <map>
#include <string>

namespace orange {
namespace {

// From the SPIR-V specification.
enum : std::uint32_t { OpName = 5, OpTypeVoid = 19, OpTypeInt = 21, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpFunctionCall = 57, OpLabel = 248, OpReturn = 253 };
constexpr std::uint32_t kFirstOutput = 28;

}  // namespace

std::vector<std::uint32_t> linkGraph(const std::vector<std::uint32_t>& shader, const std::vector<MaterialProgram::Word>& code) {
    constexpr std::size_t kHeader = 5;
    if (shader.size() < kHeader || shader[0] != 0x07230203u || code.empty() || code.size() <= code[0][0]) return {};
    std::map<std::string, std::uint32_t> names;  // Functions by name, without the types of what they take.
    std::map<std::uint32_t, std::uint32_t> returns;
    std::uint32_t voidType = 0, uintType = 0;
    std::size_t firstFunction = 0, bodyStart = 0, bodyEnd = 0;
    for (std::size_t i = kHeader; i < shader.size();) {
        const std::uint32_t op = shader[i] & 0xFFFFu;
        const std::size_t size = shader[i] >> 16;
        if (size == 0 || i + size > shader.size()) return {};
        if (op == OpName && size > 2) {
            const char* text = reinterpret_cast<const char*>(&shader[i + 2]);
            const std::string name(text, strnlen(text, (size - 2) * 4));
            if (const std::size_t end = name.find('('); end != std::string::npos) names[name.substr(0, end)] = shader[i + 1];
        }
        if (op == OpTypeVoid) voidType = shader[i + 1];
        if (op == OpTypeInt && shader[i + 2] == 32 && shader[i + 3] == 0) uintType = shader[i + 1];
        if (op == OpFunction) {
            if (firstFunction == 0) firstFunction = i;
            returns[shader[i + 2]] = shader[i + 1];
            if (const auto it = names.find("graphLinked"); it != names.end() && it->second == shader[i + 2]) bodyStart = i + size;
        }
        if (op == OpFunctionEnd && bodyStart != 0 && bodyEnd == 0) bodyEnd = i;
        i += size;
    }
    const auto function = [&](const std::string& name) {
        const auto it = names.find(name);
        return it != names.end() && returns.count(it->second) != 0 ? it->second : 0u;
    };
    const std::uint32_t seed = function("graphSeed"), number = function("graphNumber"), picture = function("graphPicture"), out = function("graphOut");
    if (bodyEnd == 0 || voidType == 0 || uintType == 0 || seed == 0 || number == 0 || picture == 0 || out == 0) return {};

    std::uint32_t next = shader[3];
    std::vector<std::uint32_t> constants;
    std::map<std::uint32_t, std::uint32_t> known;
    const auto constant = [&](std::uint32_t value) {
        const auto [it, fresh] = known.emplace(value, next);
        if (fresh) constants.insert(constants.end(), {4u << 16 | OpConstant, uintType, next++, value});
        return it->second;
    };
    std::vector<std::uint32_t> body{2u << 16 | OpLabel, next++};
    const auto call = [&](std::uint32_t f, std::initializer_list<std::uint32_t> arguments) {
        const std::uint32_t id = next++;
        body.insert(body.end(), {static_cast<std::uint32_t>(4 + arguments.size()) << 16 | OpFunctionCall, returns[f], id, f});
        body.insert(body.end(), arguments);
        return id;
    };
    std::array<std::uint32_t, 16> holds{};  // Which result is in which register.
    std::map<std::uint32_t, std::uint32_t> numbers;
    const auto operand = [&](std::uint32_t i) {
        if (i >= 16) {
            std::uint32_t& id = numbers[i];
            if (id == 0) id = call(number, {constant(i - 16)});
            return id;
        }
        if (holds[i] == 0) holds[i] = call(seed, {constant(i < 4 ? i : 0)});
        return holds[i];
    };
    for (std::uint32_t i = 1; i <= code[0][0]; ++i) {
        const MaterialProgram::Word& w = code[i];
        const std::uint32_t op = w[0] & 255;
        const std::uint32_t a = operand(w[0] >> 16 & 255);
        if (op >= kFirstOutput) {
            call(out, {constant(op), a});
            continue;
        }
        const std::uint32_t step = function("graphStep" + std::to_string(op));
        if (step == 0) return {};
        const std::uint32_t b = operand(w[0] >> 24);
        const std::uint32_t c = operand(w[1] & 255);
        // Which picture it is differs between materials that share the shader.
        const std::uint32_t z = MaterialProgram::readsPicture(w) ? call(picture, {constant(i)}) : constant(w[2]);
        holds[w[0] >> 8 & 15] = call(step, {a, b, c, z});
    }
    body.push_back(1u << 16 | OpReturn);

    std::vector<std::uint32_t> linked;
    linked.reserve(shader.size() + constants.size() + body.size());
    const auto at = [&](std::size_t i) { return shader.begin() + static_cast<std::ptrdiff_t>(i); };
    linked.insert(linked.end(), shader.begin(), at(firstFunction));
    linked.insert(linked.end(), constants.begin(), constants.end());
    linked.insert(linked.end(), at(firstFunction), at(bodyStart));
    linked.insert(linked.end(), body.begin(), body.end());
    linked.insert(linked.end(), at(bodyEnd), shader.end());
    linked[3] = next;
    return linked;
}

}  // namespace orange
