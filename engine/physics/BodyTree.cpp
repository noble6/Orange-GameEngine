#include "engine/physics/BodyTree.h"

#include <algorithm>

namespace orange {
namespace {

constexpr float kSpare = 0.1f;

float surface(const Vec3& low, const Vec3& high) {
    const Vec3 d = high - low;
    return d.x * d.y + d.y * d.z + d.z * d.x;
}

}  // namespace

void BodyTree::clear() {
    nodes_.clear();
    root_ = -1;
    free_ = -1;
}

int BodyTree::allocate() {
    if (free_ < 0) {
        nodes_.emplace_back();
        return static_cast<int>(nodes_.size()) - 1;
    }
    const int i = free_;
    free_ = nodes_[static_cast<std::size_t>(i)].parent;
    nodes_[static_cast<std::size_t>(i)] = Node{};
    return i;
}

int BodyTree::insert(int item, const Vec3& low, const Vec3& high) {
    const int leaf = allocate();
    Node& n = nodes_[static_cast<std::size_t>(leaf)];
    n.item = item;
    n.low = low - Vec3{kSpare, kSpare, kSpare};
    n.high = high + Vec3{kSpare, kSpare, kSpare};
    link(leaf);
    return leaf;
}

void BodyTree::remove(int leaf) {
    unlink(leaf);
    nodes_[static_cast<std::size_t>(leaf)].parent = free_;
    free_ = leaf;
}

void BodyTree::move(int leaf, const Vec3& low, const Vec3& high) {
    Node& n = nodes_[static_cast<std::size_t>(leaf)];
    if (n.low.x <= low.x && n.low.y <= low.y && n.low.z <= low.z && n.high.x >= high.x && n.high.y >= high.y && n.high.z >= high.z) return;
    unlink(leaf);
    n.low = low - Vec3{kSpare, kSpare, kSpare};
    n.high = high + Vec3{kSpare, kSpare, kSpare};
    link(leaf);
}

void BodyTree::link(int leaf) {
    const auto at = [&](int i) -> Node& { return nodes_[static_cast<std::size_t>(i)]; };
    if (root_ < 0) {
        root_ = leaf;
        at(leaf).parent = -1;
        return;
    }
    // Go down to where the boxes grow least.
    const Vec3 low = at(leaf).low;
    const Vec3 high = at(leaf).high;
    int i = root_;
    while (at(i).left >= 0) {
        const Node& n = at(i);
        const float joined = surface(minVec(n.low, low), maxVec(n.high, high));
        const float here = 2 * joined;
        const float passed = 2 * (joined - surface(n.low, n.high));
        const auto below = [&](int c) {
            const Node& child = at(c);
            const float grown = surface(minVec(child.low, low), maxVec(child.high, high));
            return passed + (child.left < 0 ? grown : grown - surface(child.low, child.high));
        };
        const float a = below(n.left);
        const float b = below(n.right);
        if (here < a && here < b) break;
        i = a < b ? n.left : n.right;
    }
    const int parent = allocate();
    const int above = at(i).parent;
    at(parent).parent = above;
    at(parent).left = i;
    at(parent).right = leaf;
    at(i).parent = parent;
    at(leaf).parent = parent;
    if (above < 0) root_ = parent;
    else (at(above).left == i ? at(above).left : at(above).right) = parent;
    refit(parent);
}

void BodyTree::unlink(int leaf) {
    const auto at = [&](int i) -> Node& { return nodes_[static_cast<std::size_t>(i)]; };
    if (leaf == root_) {
        root_ = -1;
        return;
    }
    const int parent = at(leaf).parent;
    const int above = at(parent).parent;
    const int sibling = at(parent).left == leaf ? at(parent).right : at(parent).left;
    at(sibling).parent = above;
    if (above < 0) root_ = sibling;
    else (at(above).left == parent ? at(above).left : at(above).right) = sibling;
    at(parent).parent = free_;
    free_ = parent;
    refit(above);
}

void BodyTree::refit(int i) {
    while (i >= 0) {
        improve(i);
        Node& n = nodes_[static_cast<std::size_t>(i)];
        const Node& a = nodes_[static_cast<std::size_t>(n.left)];
        const Node& b = nodes_[static_cast<std::size_t>(n.right)];
        n.height = 1 + std::max(a.height, b.height);
        n.low = minVec(a.low, b.low);
        n.high = maxVec(a.high, b.high);
        i = n.parent;
    }
}

float BodyTree::cost() const {
    if (root_ < 0) return 0;
    float sum = 0;
    std::vector<int> stack{root_};
    while (!stack.empty()) {
        const Node& n = nodes_[static_cast<std::size_t>(stack.back())];
        stack.pop_back();
        if (n.left < 0) continue;
        sum += 2 * surface(n.low, n.high);
        stack.push_back(n.left);
        stack.push_back(n.right);
    }
    const Node& root = nodes_[static_cast<std::size_t>(root_)];
    return 1 + sum / std::max(surface(root.low, root.high), 1e-9f);
}

// Swaps a child with one of the other child's children if that makes the box between them smaller.
// Going by size and not by height keeps a large floor near the root, where it does not blow up everything above it.
void BodyTree::improve(int ia) {
    const auto at = [&](int i) -> Node& { return nodes_[static_cast<std::size_t>(i)]; };
    Node& a = at(ia);
    float best = 0;
    int lifted = -1;
    int sunk = -1;
    const auto consider = [&](int keep, int open) {
        const Node& o = at(open);
        if (o.left < 0) return;
        const float now = surface(o.low, o.high);
        const Node& k = at(keep);
        const float withLeft = surface(minVec(k.low, at(o.left).low), maxVec(k.high, at(o.left).high));
        const float withRight = surface(minVec(k.low, at(o.right).low), maxVec(k.high, at(o.right).high));
        if (withRight - now < best) {
            best = withRight - now;
            lifted = o.left;
            sunk = keep;
        }
        if (withLeft - now < best) {
            best = withLeft - now;
            lifted = o.right;
            sunk = keep;
        }
    };
    consider(a.left, a.right);
    consider(a.right, a.left);
    if (lifted < 0) return;
    const int open = at(lifted).parent;
    Node& o = at(open);
    (a.left == sunk ? a.left : a.right) = lifted;
    (o.left == lifted ? o.left : o.right) = sunk;
    at(lifted).parent = ia;
    at(sunk).parent = open;
    o.height = 1 + std::max(at(o.left).height, at(o.right).height);
    o.low = minVec(at(o.left).low, at(o.right).low);
    o.high = maxVec(at(o.left).high, at(o.right).high);
}

}  // namespace orange
