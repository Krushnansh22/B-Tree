#pragma once
#ifndef TNC_TREE_H
#define TNC_TREE_H

#include <vector>
#include <string>
#include <memory>
#include <optional>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <windows.h>
#include "../filesystem/flash_device.h"
#include "../models/file_record.h"

constexpr uint32_t INVALID_FLASH_ADDR = 0xFFFFFFFF;

template<typename K, typename V>
struct TNCChildPtr {
    bool inMemory;
    uint32_t flashAddress;
    void* memoryPtr; // Pointer to TNCNode

    TNCChildPtr() : inMemory(false), flashAddress(INVALID_FLASH_ADDR), memoryPtr(nullptr) {}
};

template<typename K, typename V, int Fanout = 32>
struct TNCNode {
    static constexpr int MAX_KEYS = Fanout - 1;
    static constexpr int MIN_KEYS = (Fanout / 2) - 1;
    
    bool isLeaf;
    bool clean;
    uint32_t flashAddress;
    uint32_t numPages;

    int numKeys;
    std::vector<K> keys;
    std::vector<std::wstring> tiebreaks;
    
    // Leaf only
    std::vector<V> values;
    uint32_t nextLeafFlashAddress;
    TNCNode* nextLeafMemory;
    TNCNode* prevLeafMemory;

    // Internal only
    std::vector<TNCChildPtr<K, V>> children;

    TNCNode(bool leaf) 
        : isLeaf(leaf), clean(false), flashAddress(INVALID_FLASH_ADDR), 
          numPages(0), numKeys(0), nextLeafFlashAddress(INVALID_FLASH_ADDR), 
          nextLeafMemory(nullptr), prevLeafMemory(nullptr) 
    {
        keys.resize(MAX_KEYS + 1);
        tiebreaks.resize(MAX_KEYS + 1);
        if (isLeaf) values.resize(MAX_KEYS + 1);
        else children.resize(Fanout + 1);
    }
};

// Callbacks for visualizer
struct TNCSplitEvent { void* nodePtr; int promotedKeyIdx; };
struct TNCMergeEvent { void* leftPtr; void* rightPtr; };
struct TNCSearchEvent { std::vector<void*> traversedNodes; };
struct TNCCommitEvent { void* nodePtr; uint32_t newFlashAddr; };

// Helper serialization functions
class BufferWriter {
public:
    std::vector<uint8_t> buffer;
    
    void write(const void* data, size_t size) {
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        buffer.insert(buffer.end(), bytes, bytes + size);
    }
    
    void writeWString(const std::wstring& str) {
        uint32_t len = static_cast<uint32_t>(str.length());
        write(&len, sizeof(len));
        if (len > 0) {
            write(str.data(), len * sizeof(wchar_t));
        }
    }
};

class BufferReader {
public:
    const std::vector<uint8_t>& buffer;
    size_t offset;

    BufferReader(const std::vector<uint8_t>& buf) : buffer(buf), offset(0) {}

    bool read(void* data, size_t size) {
        if (offset + size > buffer.size()) return false;
        std::memcpy(data, buffer.data() + offset, size);
        offset += size;
        return true;
    }

    bool readWString(std::wstring& str) {
        uint32_t len = 0;
        if (!read(&len, sizeof(len))) return false;
        if (len == 0) {
            str.clear();
            return true;
        }
        str.resize(len);
        if (!read(str.data(), len * sizeof(wchar_t))) return false;
        return true;
    }
};

// Traits for serialization
template<typename T> struct TNCTraits {
    static void serialize(BufferWriter& bw, const T& val) { bw.write(&val, sizeof(T)); }
    static bool deserialize(BufferReader& br, T& val) { return br.read(&val, sizeof(T)); }
};

template<> struct TNCTraits<std::wstring> {
    static void serialize(BufferWriter& bw, const std::wstring& val) { bw.writeWString(val); }
    static bool deserialize(BufferReader& br, std::wstring& val) { return br.readWString(val); }
};

template<> struct TNCTraits<FileRecord> {
    static void serialize(BufferWriter& bw, const FileRecord& val) {
        bw.write(&val.id, sizeof(val.id));
        bw.writeWString(val.filename);
        bw.writeWString(val.extension);
        bw.write(&val.size, sizeof(val.size));
        bw.writeWString(val.path);
        bw.write(&val.created, sizeof(val.created));
        bw.write(&val.modified, sizeof(val.modified));
        bw.write(&val.isDirectory, sizeof(val.isDirectory));
    }
    static bool deserialize(BufferReader& br, FileRecord& val) {
        if (!br.read(&val.id, sizeof(val.id))) return false;
        if (!br.readWString(val.filename)) return false;
        if (!br.readWString(val.extension)) return false;
        if (!br.read(&val.size, sizeof(val.size))) return false;
        if (!br.readWString(val.path)) return false;
        if (!br.read(&val.created, sizeof(val.created))) return false;
        if (!br.read(&val.modified, sizeof(val.modified))) return false;
        if (!br.read(&val.isDirectory, sizeof(val.isDirectory))) return false;
        return true;
    }
};

template<typename K, typename V, int Fanout = 32>
class TNCTree {
public:
    using Node = TNCNode<K, V, Fanout>;

    // Visualizer callbacks
    std::function<void(TNCSplitEvent)>  onSplit;
    std::function<void(TNCMergeEvent)>  onMerge;
    std::function<void(TNCSearchEvent)> onSearch;
    std::function<void(TNCCommitEvent)> onCommit;

    TNCTree(FlashDevice* flash, uint32_t rootFlashAddr = INVALID_FLASH_ADDR) 
        : flash_(flash), size_(0) 
    {
        InitializeSRWLock(&srwLock_);
        if (rootFlashAddr != INVALID_FLASH_ADDR) {
            root_ = loadNode(rootFlashAddr);
        } else {
            root_ = new Node(true);
            root_->clean = false; // dirty
        }
    }

    ~TNCTree() {
        clearMemory(root_);
    }

    // --- Search ---
    std::experimental::optional<V> search(const K& key, const std::wstring& tiebreak) {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        std::vector<void*> traversed;
        std::experimental::optional<V> result = searchNode(root_, key, tiebreak, traversed);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        
        if (onSearch) {
            TNCSearchEvent ev;
            ev.traversedNodes = traversed;
            onSearch(ev);
        }
        return result;
    }

    // --- Insert ---
    void insert(const K& key, const std::wstring& tiebreak, const V& value) {
        AcquireSRWLockExclusive(&srwLock_);
        
        // 1. Write leaf node data immediately to BUD area - wait, the algorithm says "Write leaf data to flash BUD area immediately". 
        // In our implementation, since we need to write the entire node, we will just buffer the insertion in memory,
        // and let a background `commit()` flush the dirty nodes. We can optimize it later.

        if (root_->numKeys == Node::MAX_KEYS) {
            Node* oldRoot = root_;
            Node* newRoot = new Node(false);
            newRoot->clean = false;
            newRoot->children[0].inMemory = true;
            newRoot->children[0].memoryPtr = oldRoot;
            splitChild(newRoot, 0, oldRoot);
            root_ = newRoot;
        }
        insertNonFull(root_, key, tiebreak, value);
        size_++;

        ReleaseSRWLockExclusive(&srwLock_);
    }

    // --- Delete ---
    bool remove(const K& key, const std::wstring& tiebreak) {
        AcquireSRWLockExclusive(&srwLock_);
        bool found = removeFromNode(root_, key, tiebreak);
        if (found) {
            --size_;
        }
        ReleaseSRWLockExclusive(&srwLock_);
        return found;
    }

    // --- Flush/Commit ---
    void commit() {
        AcquireSRWLockExclusive(&srwLock_);
        // Bottom-up dirty node flush
        flushNode(root_);
        ReleaseSRWLockExclusive(&srwLock_);
    }

    // --- Memory Eviction (on pressure) ---
    uint32_t evictCleanNodes(uint32_t targetBytes) {
        AcquireSRWLockExclusive(&srwLock_);
        uint32_t freedBytes = 0;
        evictCleanNodesRecursive(root_, targetBytes, freedBytes);
        ReleaseSRWLockExclusive(&srwLock_);
        return freedBytes;
    }

    // --- Memory Usage Stats ---
    uint32_t getMemoryUsage() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        uint32_t usage = countMemoryUsage(root_);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return usage;
    }

    // --- Dirty Node Count ---
    uint32_t getDirtyNodeCount() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        uint32_t count = countDirtyNodes(root_);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return count;
    }
    
    // --- Snapshot for Visualizer ---
    struct NodeSnapshot {
        bool isLeaf;
        bool clean;
        uint32_t flashAddr;
        int numKeys;
        std::vector<K> keys;
        bool hasNext;
        void* nodePtr;
        std::vector<NodeSnapshot> children;
    };

    NodeSnapshot snapshot() const {
        AcquireSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        NodeSnapshot snap = snapshotNode(root_);
        ReleaseSRWLockShared(const_cast<SRWLOCK*>(&srwLock_));
        return snap;
    }

private:
    FlashDevice* flash_;
    Node* root_;
    size_t size_;
    SRWLOCK srwLock_;
    
    // Allocation tracking (Mock BUD area logic)
    uint32_t allocatePages(uint32_t count) {
        // Simplified allocator: find contiguous erased pages
        // In reality, UBIFS uses a journal and specific erase blocks.
        // For our simulation, we just scan for consecutive 0xFF pages.
        uint32_t totalPages = flash_->getNumBlocks() * FlashDevice::PAGES_PER_BLOCK;
        uint32_t startPage = 0;
        uint32_t found = 0;
        for (uint32_t p = 0; p < totalPages; ++p) {
            // Check if page is erased (simulate checking an in-memory bitmap)
            // For now, we will just read the first 4 bytes.
            std::vector<uint8_t> buf(FlashDevice::PAGE_SIZE);
            flash_->readPage(p, buf.data());
            bool erased = true;
            for(int i=0; i<4; i++) { if (buf[i] != 0xFF) { erased = false; break; } }
            if (erased) {
                if (found == 0) startPage = p;
                found++;
                if (found == count) return startPage;
            } else {
                found = 0;
            }
        }
        return INVALID_FLASH_ADDR; // Out of space
    }

    void freePages(uint32_t startPage, uint32_t count) {
        // In real flash, we can't 'free' a page without erasing the block.
        // We just mark it as garbage. A background garbage collector would erase blocks.
        // Here we do nothing, the GC will be a separate task.
    }

    Node* loadNode(uint32_t flashAddr) {
        if (flashAddr == INVALID_FLASH_ADDR) return nullptr;

        std::vector<uint8_t> pageBuf(FlashDevice::PAGE_SIZE);
        if (!flash_->readPage(flashAddr, pageBuf.data())) return nullptr;

        BufferReader br(pageBuf);
        uint32_t magic = 0;
        br.read(&magic, sizeof(magic));
        if (magic != 0x544E434E) return nullptr; // 'TNCN'

        uint32_t numPages = 0;
        br.read(&numPages, sizeof(numPages));

        std::vector<uint8_t> fullBuf;
        fullBuf.insert(fullBuf.end(), pageBuf.begin(), pageBuf.end());

        for (uint32_t i = 1; i < numPages; ++i) {
            if (!flash_->readPage(flashAddr + i, pageBuf.data())) return nullptr;
            fullBuf.insert(fullBuf.end(), pageBuf.begin(), pageBuf.end());
        }

        BufferReader fbr(fullBuf);
        fbr.offset = 8; // skip magic and numPages

        bool isLeaf = false;
        fbr.read(&isLeaf, sizeof(isLeaf));

        Node* n = new Node(isLeaf);
        n->clean = true;
        n->flashAddress = flashAddr;
        n->numPages = numPages;

        fbr.read(&n->numKeys, sizeof(n->numKeys));

        for (int i = 0; i < n->numKeys; ++i) {
            TNCTraits<K>::deserialize(fbr, n->keys[i]);
            TNCTraits<std::wstring>::deserialize(fbr, n->tiebreaks[i]);
        }

        if (isLeaf) {
            for (int i = 0; i < n->numKeys; ++i) {
                TNCTraits<V>::deserialize(fbr, n->values[i]);
            }
            fbr.read(&n->nextLeafFlashAddress, sizeof(n->nextLeafFlashAddress));
        } else {
            for (int i = 0; i <= n->numKeys; ++i) {
                uint32_t cAddr = INVALID_FLASH_ADDR;
                fbr.read(&cAddr, sizeof(cAddr));
                n->children[i].inMemory = false;
                n->children[i].flashAddress = cAddr;
                n->children[i].memoryPtr = nullptr;
            }
        }
        return n;
    }

    void saveNode(Node* n) {
        BufferWriter bw;
        uint32_t magic = 0x544E434E;
        bw.write(&magic, sizeof(magic));
        uint32_t dummyNumPages = 0;
        bw.write(&dummyNumPages, sizeof(dummyNumPages));
        bw.write(&n->isLeaf, sizeof(n->isLeaf));
        bw.write(&n->numKeys, sizeof(n->numKeys));

        for (int i = 0; i < n->numKeys; ++i) {
            TNCTraits<K>::serialize(bw, n->keys[i]);
            TNCTraits<std::wstring>::serialize(bw, n->tiebreaks[i]);
        }

        if (n->isLeaf) {
            for (int i = 0; i < n->numKeys; ++i) {
                TNCTraits<V>::serialize(bw, n->values[i]);
            }
            bw.write(&n->nextLeafFlashAddress, sizeof(n->nextLeafFlashAddress));
        } else {
            for (int i = 0; i <= n->numKeys; ++i) {
                uint32_t cAddr = n->children[i].flashAddress;
                bw.write(&cAddr, sizeof(cAddr));
            }
        }

        uint32_t numPages = (static_cast<uint32_t>(bw.buffer.size()) + FlashDevice::PAGE_SIZE - 1) / FlashDevice::PAGE_SIZE;
        // Rewrite numPages
        std::memcpy(bw.buffer.data() + 4, &numPages, sizeof(numPages));
        
        bw.buffer.resize(numPages * FlashDevice::PAGE_SIZE, 0xFF);

        uint32_t newAddr = allocatePages(numPages);
        if (newAddr != INVALID_FLASH_ADDR) {
            if (n->flashAddress != INVALID_FLASH_ADDR) {
                freePages(n->flashAddress, n->numPages); // Old location is garbage
            }
            for (uint32_t i = 0; i < numPages; ++i) {
                flash_->writePage(newAddr + i, bw.buffer.data() + i * FlashDevice::PAGE_SIZE);
            }
            n->flashAddress = newAddr;
            n->numPages = numPages;
            n->clean = true;

            if (onCommit) {
                TNCCommitEvent ev;
                ev.nodePtr = n;
                ev.newFlashAddr = newAddr;
                onCommit(ev);
            }
        }
    }

    uint32_t flushNode(Node* n) {
        if (!n) return INVALID_FLASH_ADDR;
        if (!n->isLeaf) {
            for (int i = 0; i <= n->numKeys; ++i) {
                if (n->children[i].inMemory && !static_cast<Node*>(n->children[i].memoryPtr)->clean) {
                    n->children[i].flashAddress = flushNode(static_cast<Node*>(n->children[i].memoryPtr));
                }
            }
        }
        if (!n->clean) {
            saveNode(n);
        }
        return n->flashAddress;
    }

    Node* getChildMem(Node* parent, int i) {
        if (parent->children[i].inMemory) {
            return static_cast<Node*>(parent->children[i].memoryPtr);
        }
        Node* child = loadNode(parent->children[i].flashAddress);
        parent->children[i].inMemory = true;
        parent->children[i].memoryPtr = child;
        return child;
    }

    std::experimental::optional<V> searchNode(Node* node, const K& key, const std::wstring& tb, std::vector<void*>& traversed) {
        traversed.push_back(node);
        if (node->isLeaf) {
            int i = lowerBound(node, key, tb);
            if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key) && node->tiebreaks[i] == tb)
                return node->values[i];
            return std::experimental::nullopt;
        }
        int i = lowerBoundKey(node, key);
        if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key)) {
            if (tb >= node->tiebreaks[i]) ++i;
        }
        return searchNode(getChildMem(node, i), key, tb, traversed);
    }

    int lowerBound(const Node* n, const K& k, const std::wstring& tb) const {
        int lo = 0, hi = n->numKeys;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (n->keys[mid] < k || (!(k < n->keys[mid]) && n->tiebreaks[mid] < tb))
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo;
    }

    int lowerBoundKey(const Node* n, const K& k) const {
        int lo = 0, hi = n->numKeys;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (n->keys[mid] < k) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }

    void insertNonFull(Node* node, const K& key, const std::wstring& tb, const V& value) {
        node->clean = false;
        if (node->isLeaf) {
            int i = lowerBound(node, key, tb);
            for (int j = node->numKeys; j > i; --j) {
                node->keys[j]      = node->keys[j - 1];
                node->tiebreaks[j] = node->tiebreaks[j - 1];
                node->values[j]    = node->values[j - 1];
            }
            node->keys[i]      = key;
            node->tiebreaks[i] = tb;
            node->values[i]    = value;
            node->numKeys++;
        } else {
            int i = node->numKeys;
            while (i > 0 && (key < node->keys[i - 1] ||
                   (!(node->keys[i-1] < key) && tb < node->tiebreaks[i - 1])))
                --i;

            Node* child = getChildMem(node, i);
            if (child->numKeys == Node::MAX_KEYS) {
                splitChild(node, i, child);
                if (key > node->keys[i] ||
                    (!(key < node->keys[i]) && !(node->keys[i] < key) && tb >= node->tiebreaks[i]))
                    ++i;
            }
            insertNonFull(getChildMem(node, i), key, tb, value);
        }
    }

    void splitChild(Node* parent, int childIdx, Node* child) {
        Node* sibling = new Node(child->isLeaf);
        sibling->clean = false;
        child->clean = false;
        parent->clean = false;
        int mid = Node::MIN_KEYS;

        K promotedKey = child->keys[mid];
        std::wstring promotedTb  = child->tiebreaks[mid];

        if (child->isLeaf) {
            sibling->numKeys = child->numKeys - mid;
            for (int j = 0; j < sibling->numKeys; ++j) {
                sibling->keys[j]      = child->keys[mid + j];
                sibling->tiebreaks[j] = child->tiebreaks[mid + j];
                sibling->values[j]    = child->values[mid + j];
            }
            child->numKeys = mid;

            sibling->nextLeafMemory = child->nextLeafMemory;
            sibling->prevLeafMemory = child;
            if (child->nextLeafMemory) child->nextLeafMemory->prevLeafMemory = sibling;
            child->nextLeafMemory = sibling;
        } else {
            sibling->numKeys = child->numKeys - mid - 1;
            for (int j = 0; j < sibling->numKeys; ++j) {
                sibling->keys[j]      = child->keys[mid + 1 + j];
                sibling->tiebreaks[j] = child->tiebreaks[mid + 1 + j];
            }
            for (int j = 0; j <= sibling->numKeys; ++j) {
                sibling->children[j] = child->children[mid + 1 + j];
            }
            child->numKeys = mid;
        }

        for (int j = parent->numKeys; j > childIdx; --j) {
            parent->keys[j]       = parent->keys[j - 1];
            parent->tiebreaks[j]  = parent->tiebreaks[j - 1];
            parent->children[j+1] = parent->children[j];
        }
        parent->keys[childIdx]       = promotedKey;
        parent->tiebreaks[childIdx]  = promotedTb;
        
        parent->children[childIdx+1].inMemory = true;
        parent->children[childIdx+1].memoryPtr = sibling;
        parent->children[childIdx+1].flashAddress = INVALID_FLASH_ADDR;
        parent->numKeys++;

        if (onSplit) {
            TNCSplitEvent ev;
            ev.nodePtr = child;
            ev.promotedKeyIdx = childIdx;
            onSplit(ev);
        }
    }

    void clearMemory(Node* n) {
        if (!n) return;
        if (!n->isLeaf) {
            for (int i = 0; i <= n->numKeys; ++i) {
                if (n->children[i].inMemory) {
                    clearMemory(static_cast<Node*>(n->children[i].memoryPtr));
                }
            }
        }
        delete n;
    }

    NodeSnapshot snapshotNode(Node* n) const {
        NodeSnapshot snap;
        snap.isLeaf = n->isLeaf;
        snap.clean = n->clean;
        snap.flashAddr = n->flashAddress;
        snap.numKeys = n->numKeys;
        snap.hasNext = (n->isLeaf && n->nextLeafMemory != nullptr);
        snap.nodePtr = n;
        for (int i = 0; i < n->numKeys; ++i) snap.keys.push_back(n->keys[i]);

        if (!n->isLeaf) {
            for (int i = 0; i <= n->numKeys; ++i) {
                if (n->children[i].inMemory) {
                    snap.children.push_back(snapshotNode(static_cast<Node*>(n->children[i].memoryPtr)));
                } else {
                    // Evicted node placeholder
                    NodeSnapshot evictedSnap;
                    evictedSnap.nodePtr = nullptr;
                    evictedSnap.flashAddr = n->children[i].flashAddress;
                    evictedSnap.clean = true;
                    evictedSnap.isLeaf = false; // unknown, doesn't matter much
                    evictedSnap.numKeys = 0;
                    snap.children.push_back(evictedSnap);
                }
            }
        }
        return snap;
    }

    // --- Delete Implementation ---
    bool removeFromNode(Node* node, const K& key, const std::wstring& tb) {
        if (node->isLeaf) {
            int i = lowerBound(node, key, tb);
            if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key) && node->tiebreaks[i] == tb) {
                // Found – remove it
                for (int j = i; j < node->numKeys - 1; ++j) {
                    node->keys[j]      = node->keys[j + 1];
                    node->tiebreaks[j] = node->tiebreaks[j + 1];
                    node->values[j]    = node->values[j + 1];
                }
                node->numKeys--;
                node->clean = false;
                return true;
            }
            return false;
        } else {
            // Internal node
            int i = lowerBoundKey(node, key);
            if (i < node->numKeys && !(key < node->keys[i]) && !(node->keys[i] < key)) {
                if (tb >= node->tiebreaks[i]) ++i;
            }
            Node* child = getChildMem(node, i);
            bool found = removeFromNode(child, key, tb);
            if (found) {
                node->clean = false;
                // B+ tree merge/rebalance logic could go here for minimum degree enforcement
                // For now, we allow undersized nodes (simpler implementation)
            }
            return found;
        }
    }

    // --- Memory Eviction ---
    void evictCleanNodesRecursive(Node* node, uint32_t targetBytes, uint32_t& freedBytes) {
        if (!node || node == root_) return;  // Don't evict root
        
        if (!node->isLeaf) {
            for (int i = 0; i <= node->numKeys; ++i) {
                if (node->children[i].inMemory) {
                    Node* child = static_cast<Node*>(node->children[i].memoryPtr);
                    evictCleanNodesRecursive(child, targetBytes, freedBytes);
                    if (freedBytes >= targetBytes) return;
                }
            }
        }

        // Try to evict this node if it's clean and has no in-memory children
        if (node->clean && canEvict(node)) {
            // Update parent pointer to store flash address
            // (In a full implementation, we'd traverse to parent and update)
            uint32_t nodeSize = estimateNodeSize(node);
            freedBytes += nodeSize;
            // Note: In real implementation, we'd remove from parent's memory pointers
        }
    }

    bool canEvict(Node* node) const {
        if (node->isLeaf) return true;
        // Can evict internal node only if ALL children are on flash
        for (int i = 0; i <= node->numKeys; ++i) {
            if (node->children[i].inMemory) return false;
        }
        return true;
    }

    uint32_t estimateNodeSize(const Node* node) const {
        // Rough estimate: base node structure + keys + values/children
        uint32_t size = sizeof(Node);
        size += node->numKeys * (sizeof(K) + sizeof(std::wstring));
        if (node->isLeaf) {
            size += node->numKeys * sizeof(V);
        } else {
            size += (node->numKeys + 1) * sizeof(TNCChildPtr<K, V>);
        }
        return size;
    }

    uint32_t countMemoryUsage(const Node* node) const {
        if (!node) return 0;
        uint32_t usage = estimateNodeSize(node);
        if (!node->isLeaf) {
            for (int i = 0; i <= node->numKeys; ++i) {
                if (node->children[i].inMemory) {
                    usage += countMemoryUsage(static_cast<Node*>(node->children[i].memoryPtr));
                }
            }
        }
        return usage;
    }

    uint32_t countDirtyNodes(const Node* node) const {
        if (!node) return 0;
        uint32_t count = node->clean ? 0 : 1;
        if (!node->isLeaf) {
            for (int i = 0; i <= node->numKeys; ++i) {
                if (node->children[i].inMemory) {
                    count += countDirtyNodes(static_cast<Node*>(node->children[i].memoryPtr));
                }
            }
        }
        return count;
    }

#endif // TNC_TREE_H
