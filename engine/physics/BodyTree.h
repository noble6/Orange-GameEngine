#pragma once
// A tree of boxes, so that a ray or a character looks at what is near and not at everything there is.
// Boxes are kept a little larger than they need to be: something that trembles or rolls slowly rarely moves in the tree.

#include <cstdint>
#include <vector>

#include "engine/core/Math.h"

namespace orange {

class BodyTree {
public:
    void clear();
    int insert(int item, const Vec3& low, const Vec3& high);
    void remove(int leaf);
    // Does nothing while the box is inside of the one the tree has.
    void move(int leaf, const Vec3& low, const Vec3& high);
    void rename(int leaf, int item) { nodes_[static_cast<std::size_t>(leaf)].item = item; }
    int height() const { return root_ < 0 ? 0 : nodes_[static_cast<std::size_t>(root_)].height; }

    // How many boxes a search for something small looks at, on average over the whole tree.
    float cost() const;

    // In no useful order. Sort what you get if the order matters.
    template <class F>
    void query(const Vec3& low, const Vec3& high, F&& found) const {
        if (tooDeep()) return everything(found);
        int stack[kStack];
        int n = 0;
        if (root_ >= 0) stack[n++] = root_;
        while (n > 0) {
            const Node& node = nodes_[static_cast<std::size_t>(stack[--n])];
            if (node.low.x > high.x || node.high.x < low.x || node.low.y > high.y || node.high.y < low.y || node.low.z > high.z || node.high.z < low.z) continue;
            if (node.left < 0) {
                found(node.item);
            } else {
                stack[n++] = node.left;
                stack[n++] = node.right;
            }
        }
    }

    // found(item) returns how far it is still worth looking. Near boxes come first.
    template <class F>
    void ray(const Vec3& origin, const Vec3& direction, float distance, F&& found) const {
        if (tooDeep()) return everything([&](int item) { found(item); });
        struct Entry {
            int node;
            float from;
        };
        const Vec3 inverse{1 / direction.x, 1 / direction.y, 1 / direction.z};
        const auto enter = [&](int i) {
            const Node& n = nodes_[static_cast<std::size_t>(i)];
            float from = 0;
            float to = distance;
            const auto slab = [&](float low, float high, float o, float d, float inv) {
                if (d == 0) {
                    if (o < low || o > high) to = -1;
                    return;
                }
                const float a = (low - o) * inv;
                const float b = (high - o) * inv;
                from = std::max(from, std::min(a, b));
                to = std::min(to, std::max(a, b));
            };
            slab(n.low.x, n.high.x, origin.x, direction.x, inverse.x);
            slab(n.low.y, n.high.y, origin.y, direction.y, inverse.y);
            slab(n.low.z, n.high.z, origin.z, direction.z, inverse.z);
            return from <= to ? from : -1.0f;
        };
        Entry stack[kStack];
        int n = 0;
        if (root_ >= 0) {
            if (const float f = enter(root_); f >= 0) stack[n++] = {root_, f};
        }
        while (n > 0) {
            const Entry e = stack[--n];
            if (e.from > distance) continue;
            const Node& node = nodes_[static_cast<std::size_t>(e.node)];
            if (node.left < 0) {
                distance = std::min(distance, found(node.item));
                continue;
            }
            const float a = enter(node.left);
            const float b = enter(node.right);
            if (a >= 0 && b >= 0) {
                stack[n++] = a < b ? Entry{node.right, b} : Entry{node.left, a};
                stack[n++] = a < b ? Entry{node.left, a} : Entry{node.right, b};
            } else if (a >= 0) {
                stack[n++] = {node.left, a};
            } else if (b >= 0) {
                stack[n++] = {node.right, b};
            }
        }
    }

private:
    static constexpr int kStack = 256;
    // Never seen, but nothing forbids a tree this deep. Then every leaf is looked at.
    bool tooDeep() const { return height() >= kStack - 2; }
    template <class F>
    void everything(F&& found) const {
        std::vector<int> stack{root_};
        while (!stack.empty()) {
            const Node& n = nodes_[static_cast<std::size_t>(stack.back())];
            stack.pop_back();
            if (n.left < 0) {
                found(n.item);
            } else {
                stack.push_back(n.left);
                stack.push_back(n.right);
            }
        }
    }
    struct Node {
        Vec3 low{};
        int left = -1;  // -1: a leaf.
        Vec3 high{};
        int right = -1;
        int parent = -1;  // The next free node, for one that is not used.
        int height = 0;
        int item = -1;
    };
    int allocate();
    void link(int leaf);
    void unlink(int leaf);
    void improve(int node);
    void refit(int node);

    std::vector<Node> nodes_;
    int root_ = -1;
    int free_ = -1;
};

}  // namespace orange
