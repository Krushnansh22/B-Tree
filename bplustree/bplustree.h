#pragma once
#ifndef BPLUSTREE_H
#define BPLUSTREE_H

/*
 * BPlusTree<K, V, t>
 *
 * Generic B+ Tree with RUNTIME-configurable order M (passed to constructor).
 *   M  = max keys per node  (default = 2*t-1, matching old compile-time behaviour)
 *   min keys per leaf     = ceil(M/2)
 *   min keys per internal = ceil(M/2) - 1
 *
 * Template parameter t is kept for ABI/API compatibility but the actual
 * capacity is determined by the runtime M passed to the constructor.
 * Use rebuild(newM) to change order without re-creating the object.
 *
 * Thread safety: Reader-Writer lock (SRWLOCK) guards all operations.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cassert>
#include <functional>
#include <memory>
#include <experimental/optional>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Animation callback types
// ---------------------------------------------------------------------------
struct SplitEvent  { void* nodePtr; int promotedKeyIdx; };
struct MergeEvent  { void* leftPtr; void* rightPtr; };
struct SearchEvent { std::vector<void*> traversedNodes; };

// ---------------------------------------------------------------------------
// Node – dynamic arrays so capacity is determined at runtime by the tree's M_
// ---------------------------------------------------------------------------
template<typename K, typename V, int /*t*/ = 4>
struct BPTNode {
    // Legacy static constants kept for any code that references them directly
    static constexpr int MAX_KEYS     = 7;
    static constexpr int MIN_KEYS     = 3;
    static constexpr int MAX_CHILDREN = 8;

    bool                      isLeaf;
    int                       numKeys;
    std::vector<K>            keys;
    std::vector<std::wstring> tiebreaks;
    std::vector<V>            values;
    std::vector<BPTNode*>     children;
    BPTNode*                  next;
    BPTNode*                  prev;

    // maxKeys = M (runtime).  Allocate M+1 slots to allow a transient overflow
    // during split before the extra entry is moved up.
    explicit BPTNode(bool leaf, int maxKeys)
        : isLeaf(leaf), numKeys(0), next(nullptr), prev(nullptr)
    {
        int cap = maxKeys + 1;   // +1 scratch for overflow
        keys.resize(cap);
        tiebreaks.resize(cap);
        values.resize(cap);
        children.resize(cap + 1, nullptr);   // children count = keys+1
    }
};

// ---------------------------------------------------------------------------
// BPlusTree
// ---------------------------------------------------------------------------
template<typename K, typename V, int t = 4>
class BPlusTree {
public:
    using Node   = BPTNode<K, V, t>;
    using KeyVal = std::pair<K, V>;

    std::function<void(SplitEvent)>  onSplit;
    std::function<void(MergeEvent)>  onMerge;
    std::function<void(SearchEvent)> onSearch;

    // Default M = 2*t-1 (matches old compile-time behaviour for t=4 → M=7)
    explicit BPlusTree(int M = 2 * t - 1)
        : root_(nullptr), size_(0), M_(clampM(M))
    {
        InitializeSRWLock(&srwLock_);
        root_ = makeNode(true);
    }

    ~BPlusTree() { clearNode(root_); }

    BPlusTree(const BPlusTree&)            = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;

    BPlusTree(BPlusTree&& o) noexcept
        : root_(o.root_), size_(o.size_), M_(o.M_)
    {
        InitializeSRWLock(&srwLock_);
        o.root_ = nullptr; o.size_ = 0;
    }

    int    order()        const { return M_; }
    int    minLeafKeys()  const { return (M_ + 1) / 2; }      // ceil(M/2)
    int    minInternalKeys() const { return minLeafKeys() - 1; }

    size_t size() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        size_t s = size_;
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return s;
    }

    int height() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        int h = computeHeight(root_);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return h;
    }

    // -----------------------------------------------------------------------
    void insert(const K& key, const std::wstring& tiebreak, const V& value) {
        AcquireSRWLockExclusive(&srwLock_);
        if (root_->numKeys == M_) {
            Node* oldRoot = root_;
            Node* newRoot = makeNode(false);
            newRoot->children[0] = oldRoot;
            splitChild(newRoot, 0, oldRoot);
            root_ = newRoot;
        }
        insertNonFull(root_, key, tiebreak, value);
        ++size_;
        ReleaseSRWLockExclusive(&srwLock_);
    }

    bool remove(const K& key, const std::wstring& tiebreak) {
        AcquireSRWLockExclusive(&srwLock_);
        bool found = removeFromNode(root_, key, tiebreak);
        if (found) {
            --size_;
            if (!root_->isLeaf && root_->numKeys == 0) {
                Node* old = root_;
                root_ = root_->children[0];
                delete old;
            }
        }
        ReleaseSRWLockExclusive(&srwLock_);
        return found;
    }

    std::experimental::optional<V> search(const K& key, const std::wstring& tiebreak) const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        std::vector<Node*> traversed;
        auto result = searchNode(root_, key, tiebreak, traversed);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        if (onSearch) {
            SearchEvent ev;
            for (auto* n : traversed) ev.traversedNodes.push_back(static_cast<void*>(n));
            onSearch(ev);
        }
        return result;
    }

    std::vector<V> rangeQuery(const K& low, const K& high) const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        std::vector<V> results;
        rangeQueryImpl(root_, low, high, results);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return results;
    }

    std::vector<V> prefixSearch(const K& prefix) const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        std::vector<V> results;
        prefixSearchImpl(root_, prefix, results);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return results;
    }

    std::vector<V> traverseAscending() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        std::vector<V> result;
        Node* leaf = leftmostLeaf(root_);
        while (leaf) {
            for (int i = 0; i < leaf->numKeys; ++i)
                result.push_back(leaf->values[i]);
            leaf = leaf->next;
        }
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return result;
    }

    std::vector<V> traverseDescending() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        std::vector<V> result;
        Node* leaf = rightmostLeaf(root_);
        while (leaf) {
            for (int i = leaf->numKeys - 1; i >= 0; --i)
                result.push_back(leaf->values[i]);
            leaf = leaf->prev;
        }
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return result;
    }

    // -----------------------------------------------------------------------
    // Snapshot for visualizer
    // -----------------------------------------------------------------------
    struct NodeSnapshot {
        bool              isLeaf;
        int               numKeys;
        std::vector<K>    keys;
        bool              hasNext;
        void*             nodePtr;
        std::vector<NodeSnapshot> children;
    };

    NodeSnapshot snapshot() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        NodeSnapshot snap = snapshotNode(root_);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return snap;
    }

    // Clear (keep same M)
    void clear() {
        AcquireSRWLockExclusive(&srwLock_);
        clearNode(root_);
        root_ = makeNode(true);
        size_ = 0;
        ReleaseSRWLockExclusive(&srwLock_);
    }

    // Change order and clear tree
    void rebuild(int newM) {
        AcquireSRWLockExclusive(&srwLock_);
        clearNode(root_);
        M_    = clampM(newM);
        root_ = makeNode(true);
        size_ = 0;
        ReleaseSRWLockExclusive(&srwLock_);
    }

    // -----------------------------------------------------------------------
private:
    Node*   root_;
    size_t  size_;
    int     M_;       // max keys per node (runtime)
    SRWLOCK srwLock_;

    static int clampM(int m) {
        if (m < 3)   return 3;
        if (m > 200) return 200;
        return m;
    }

    Node* makeNode(bool leaf) const { return new Node(leaf, M_); }

    static int computeHeight(const Node* n) {
        if (!n) return 0;
        if (n->isLeaf) return 1;
        return 1 + computeHeight(n->children[0]);
    }
    static Node* leftmostLeaf(Node* n) {
        while (n && !n->isLeaf) n = n->children[0];
        return n;
    }
    static Node* rightmostLeaf(Node* n) {
        while (n && !n->isLeaf) n = n->children[n->numKeys];
        return n;
    }
    static void clearNode(Node* n) {
        if (!n) return;
        if (!n->isLeaf)
            for (int i = 0; i <= n->numKeys; ++i) clearNode(n->children[i]);
        delete n;
    }

    // Binary search helpers
    static int lowerBound(const Node* n, const K& k, const std::wstring& tb) {
        int lo = 0, hi = n->numKeys;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (n->keys[mid] < k || (!(k < n->keys[mid]) && n->tiebreaks[mid] < tb))
                lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }
    static int lowerBoundKey(const Node* n, const K& k) {
        int lo = 0, hi = n->numKeys;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (n->keys[mid] < k) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }

    // ------ Insert ----------------------------------------------------------
    void insertNonFull(Node* node, const K& key, const std::wstring& tb, const V& value) {
        if (node->isLeaf) {
            int i = lowerBound(node, key, tb);
            for (int j = node->numKeys; j > i; --j) {
                node->keys[j]      = node->keys[j-1];
                node->tiebreaks[j] = node->tiebreaks[j-1];
                node->values[j]    = node->values[j-1];
            }
            node->keys[i]      = key;
            node->tiebreaks[i] = tb;
            node->values[i]    = value;
            node->numKeys++;
        } else {
            int i = node->numKeys;
            while (i > 0 && (key < node->keys[i-1] ||
                   (!(node->keys[i-1] < key) && tb < node->tiebreaks[i-1])))
                --i;
            Node* child = node->children[i];
            if (child->numKeys == M_) {
                splitChild(node, i, child);
                if (key > node->keys[i] ||
                    (!(key < node->keys[i]) && !(node->keys[i] < key) && tb >= node->tiebreaks[i]))
                    ++i;
            }
            insertNonFull(node->children[i], key, tb, value);
        }
    }

    void splitChild(Node* parent, int childIdx, Node* child) {
        Node* sibling = makeNode(child->isLeaf);
        // Split at floor(M/2): left keeps [0..mid), right gets [mid..numKeys)
        // For leaf: promoted key = keys[mid], stays in right too (B+ property)
        // For internal: promoted key = keys[mid], removed from children
        int mid = M_ / 2;

        K            promotedKey = child->keys[mid];
        std::wstring promotedTb  = child->tiebreaks[mid];

        if (child->isLeaf) {
            sibling->numKeys = child->numKeys - mid;
            for (int j = 0; j < sibling->numKeys; ++j) {
                sibling->keys[j]      = child->keys[mid + j];
                sibling->tiebreaks[j] = child->tiebreaks[mid + j];
                sibling->values[j]    = child->values[mid + j];
            }
            child->numKeys = mid;
            // Fix linked list
            sibling->next = child->next;
            sibling->prev = child;
            if (child->next) child->next->prev = sibling;
            child->next   = sibling;
        } else {
            sibling->numKeys = child->numKeys - mid - 1;
            for (int j = 0; j < sibling->numKeys; ++j) {
                sibling->keys[j]      = child->keys[mid + 1 + j];
                sibling->tiebreaks[j] = child->tiebreaks[mid + 1 + j];
            }
            for (int j = 0; j <= sibling->numKeys; ++j)
                sibling->children[j] = child->children[mid + 1 + j];
            child->numKeys = mid;
        }

        // Insert promoted key+sibling into parent
        for (int j = parent->numKeys; j > childIdx; --j) {
            parent->keys[j]       = parent->keys[j-1];
            parent->tiebreaks[j]  = parent->tiebreaks[j-1];
            parent->children[j+1] = parent->children[j];
        }
        parent->keys[childIdx]       = promotedKey;
        parent->tiebreaks[childIdx]  = promotedTb;
        parent->children[childIdx+1] = sibling;
        parent->numKeys++;

        if (onSplit) {
            SplitEvent ev{ static_cast<void*>(child), childIdx };
            onSplit(ev);
        }
    }

    // ------ Delete ----------------------------------------------------------
    bool removeFromNode(Node* node, const K& key, const std::wstring& tb) {
        if (node->isLeaf) {
            int i = lowerBound(node, key, tb);
            if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key)
                && node->tiebreaks[i] == tb)
            {
                for (int j = i; j < node->numKeys - 1; ++j) {
                    node->keys[j]      = node->keys[j+1];
                    node->tiebreaks[j] = node->tiebreaks[j+1];
                    node->values[j]    = node->values[j+1];
                }
                node->numKeys--;
                return true;
            }
            return false;
        }

        int i = lowerBoundKey(node, key);
        if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key))
            if (tb >= node->tiebreaks[i]) ++i;

        Node* child = node->children[i];
        int   minK  = child->isLeaf ? minLeafKeys() : minInternalKeys();
        if (child->numKeys <= minK)
            rebalanceChild(node, i);

        return removeFromNode(node->children[findChildIndex(node, key, tb)], key, tb);
    }

    int findChildIndex(const Node* node, const K& key, const std::wstring& tb) const {
        int i = lowerBoundKey(node, key);
        if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key))
            if (tb >= node->tiebreaks[i]) ++i;
        return i;
    }

    void rebalanceChild(Node* parent, int i) {
        Node* child = parent->children[i];
        int   minK  = child->isLeaf ? minLeafKeys() : minInternalKeys();
        if (i > 0 && parent->children[i-1]->numKeys > minK)
            { borrowFromLeft(parent, i); return; }
        if (i < parent->numKeys && parent->children[i+1]->numKeys > minK)
            { borrowFromRight(parent, i); return; }
        if (i > 0) mergeChildren(parent, i-1);
        else        mergeChildren(parent, i);
    }

    void borrowFromLeft(Node* parent, int i) {
        Node* child   = parent->children[i];
        Node* leftSib = parent->children[i-1];
        // Shift child right by 1
        for (int j = child->numKeys; j > 0; --j) {
            child->keys[j]      = child->keys[j-1];
            child->tiebreaks[j] = child->tiebreaks[j-1];
            if (child->isLeaf) child->values[j] = child->values[j-1];
        }
        if (!child->isLeaf)
            for (int j = child->numKeys+1; j > 0; --j)
                child->children[j] = child->children[j-1];

        if (child->isLeaf) {
            child->keys[0]      = leftSib->keys[leftSib->numKeys-1];
            child->tiebreaks[0] = leftSib->tiebreaks[leftSib->numKeys-1];
            child->values[0]    = leftSib->values[leftSib->numKeys-1];
            parent->keys[i-1]      = child->keys[0];
            parent->tiebreaks[i-1] = child->tiebreaks[0];
        } else {
            child->keys[0]      = parent->keys[i-1];
            child->tiebreaks[0] = parent->tiebreaks[i-1];
            child->children[0]  = leftSib->children[leftSib->numKeys];
            parent->keys[i-1]      = leftSib->keys[leftSib->numKeys-1];
            parent->tiebreaks[i-1] = leftSib->tiebreaks[leftSib->numKeys-1];
        }
        leftSib->numKeys--;
        child->numKeys++;
    }

    void borrowFromRight(Node* parent, int i) {
        Node* child    = parent->children[i];
        Node* rightSib = parent->children[i+1];
        if (child->isLeaf) {
            child->keys[child->numKeys]      = rightSib->keys[0];
            child->tiebreaks[child->numKeys] = rightSib->tiebreaks[0];
            child->values[child->numKeys]    = rightSib->values[0];
            for (int j = 0; j < rightSib->numKeys-1; ++j) {
                rightSib->keys[j]      = rightSib->keys[j+1];
                rightSib->tiebreaks[j] = rightSib->tiebreaks[j+1];
                rightSib->values[j]    = rightSib->values[j+1];
            }
            parent->keys[i]      = rightSib->keys[0];
            parent->tiebreaks[i] = rightSib->tiebreaks[0];
        } else {
            child->keys[child->numKeys]         = parent->keys[i];
            child->tiebreaks[child->numKeys]    = parent->tiebreaks[i];
            child->children[child->numKeys+1]   = rightSib->children[0];
            parent->keys[i]      = rightSib->keys[0];
            parent->tiebreaks[i] = rightSib->tiebreaks[0];
            for (int j = 0; j < rightSib->numKeys-1; ++j) {
                rightSib->keys[j]      = rightSib->keys[j+1];
                rightSib->tiebreaks[j] = rightSib->tiebreaks[j+1];
            }
            for (int j = 0; j < rightSib->numKeys; ++j)
                rightSib->children[j] = rightSib->children[j+1];
        }
        child->numKeys++;
        rightSib->numKeys--;
    }

    void mergeChildren(Node* parent, int i) {
        Node* left  = parent->children[i];
        Node* right = parent->children[i+1];

        if (!left->isLeaf) {
            left->keys[left->numKeys]      = parent->keys[i];
            left->tiebreaks[left->numKeys] = parent->tiebreaks[i];
            left->numKeys++;
        }
        for (int j = 0; j < right->numKeys; ++j) {
            left->keys[left->numKeys]      = right->keys[j];
            left->tiebreaks[left->numKeys] = right->tiebreaks[j];
            if (left->isLeaf) left->values[left->numKeys] = right->values[j];
            left->numKeys++;
        }
        if (!left->isLeaf)
            for (int j = 0; j <= right->numKeys; ++j)
                left->children[left->numKeys - right->numKeys + j] = right->children[j];

        if (left->isLeaf) {
            left->next = right->next;
            if (right->next) right->next->prev = left;
        }

        for (int j = i; j < parent->numKeys-1; ++j) {
            parent->keys[j]       = parent->keys[j+1];
            parent->tiebreaks[j]  = parent->tiebreaks[j+1];
            parent->children[j+1] = parent->children[j+2];
        }
        parent->numKeys--;

        if (onMerge) {
            MergeEvent ev{ static_cast<void*>(left), static_cast<void*>(right) };
            onMerge(ev);
        }
        delete right;
    }

    // ------ Search ----------------------------------------------------------
    std::experimental::optional<V> searchNode(Node* node, const K& key,
        const std::wstring& tb, std::vector<Node*>& traversed) const
    {
        traversed.push_back(node);
        if (node->isLeaf) {
            int i = lowerBound(node, key, tb);
            if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key)
                && node->tiebreaks[i] == tb)
                return node->values[i];
            return std::experimental::nullopt;
        }
        int i = lowerBoundKey(node, key);
        if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key))
            if (tb >= node->tiebreaks[i]) ++i;
        return searchNode(node->children[i], key, tb, traversed);
    }

    void rangeQueryImpl(Node* node, const K& low, const K& high,
                        std::vector<V>& results) const
    {
        if (node->isLeaf) {
            int i = lowerBoundKey(node, low);
            while (i < node->numKeys && !(high < node->keys[i])) {
                results.push_back(node->values[i]);
                ++i;
            }
            if (i == node->numKeys && node->next)
                rangeQueryLeaf(node->next, high, results);
        } else {
            int i = lowerBoundKey(node, low);
            rangeQueryImpl(node->children[i], low, high, results);
        }
    }

    static void rangeQueryLeaf(Node* leaf, const K& high, std::vector<V>& results) {
        while (leaf) {
            for (int i = 0; i < leaf->numKeys; ++i) {
                if (high < leaf->keys[i]) return;
                results.push_back(leaf->values[i]);
            }
            leaf = leaf->next;
        }
    }

    void prefixSearchImpl(Node* node, const K& prefix, std::vector<V>& results) const {
        if (node->isLeaf) {
            Node* leaf = node;
            while (leaf) {
                bool anyMatch = false;
                for (int i = 0; i < leaf->numKeys; ++i) {
                    const K& k = leaf->keys[i];
                    if (k.size() >= prefix.size() && k.substr(0, prefix.size()) == prefix) {
                        results.push_back(leaf->values[i]); anyMatch = true;
                    } else if (anyMatch) return;
                    else if (k > prefix) return;
                }
                leaf = leaf->next;
            }
        } else {
            int i = lowerBoundKey(node, prefix);
            if (i > 0) --i;
            prefixSearchImpl(node->children[i], prefix, results);
        }
    }

    NodeSnapshot snapshotNode(const Node* n) const {
        NodeSnapshot snap;
        snap.isLeaf  = n->isLeaf;
        snap.numKeys = n->numKeys;
        snap.nodePtr = const_cast<void*>(static_cast<const void*>(n));
        snap.hasNext = (n->isLeaf && n->next != nullptr);
        for (int i = 0; i < n->numKeys; ++i)
            snap.keys.push_back(n->keys[i]);
        if (!n->isLeaf)
            for (int i = 0; i <= n->numKeys; ++i)
                snap.children.push_back(snapshotNode(n->children[i]));
        return snap;
    }
};

#endif // BPLUSTREE_H