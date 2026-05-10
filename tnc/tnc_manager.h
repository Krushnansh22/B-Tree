#pragma once
#ifndef TNC_MANAGER_H
#define TNC_MANAGER_H

#include "tnc_tree.h"
#include "tnc_journal.h"
#include <cstdint>
#include <vector>
#include <set>
#include <algorithm>
#include <windows.h>

/**
 * TNC Configuration Parameters
 * 
 * These parameters control the behavior of the TNC algorithm and can be tuned
 * for different use cases (embedded systems, mobile, desktop, etc.)
 */
struct TNCConfig {
    // Maximum number of index nodes to hold in RAM at once
    uint32_t maxBufferNodes = 25000;

    // Target percentage of nodes to free during memory pressure eviction
    // (0-100, typically 25%)
    uint32_t shrinkRatio = 25;

    // B+ tree fanout (default 32 is optimal for flash)
    // Fanout determines max children per node: max_keys = fanout - 1
    int fanout = 32;

    // Threshold for automatic commit (dirty node count)
    uint32_t commitThreshold = 10000;

    // Threshold for automatic commit (memory usage in bytes)
    uint32_t memoryCommitThreshold = 100 * 1024 * 1024;  // 100 MB

    // Threshold for automatic eviction (memory usage in bytes)
    uint32_t memoryEvictionThreshold = 50 * 1024 * 1024;  // 50 MB

    // Enable journal logging for power loss recovery
    bool enableJournal = true;

    // Enable garbage collection background thread
    bool enableGarbageCollection = true;

    // GC run interval in milliseconds
    uint32_t gcIntervalMs = 5000;

    // Maximum percentage of each block that can be garbage before GC triggers
    uint32_t gcThresholdPercent = 50;
};

/**
 * Garbage Collection Manager
 * 
 * Tracks garbage (deleted) pages on flash and schedules background garbage
 * collection to reclaim space. UBIFS uses a dedicated GC thread; we simulate
 * this with periodic scans.
 */
class TNCGarbageCollector {
public:
    struct GarbageBlock {
        uint32_t blockId;
        uint32_t garbagePages;
        uint32_t totalPages;

        double getGarbageRatio() const {
            return totalPages > 0 ? (double)garbagePages / totalPages : 0.0;
        }
    };

    TNCGarbageCollector(FlashDevice* flash, const TNCConfig& config)
        : flash_(flash), config_(config), totalGarbagePages_(0),
          blockGarbageMap_(flash->getNumBlocks(), 0)
    {
    }

    // Mark a range of pages as garbage
    void markGarbage(uint32_t startPage, uint32_t pageCount) {
        uint32_t blockId = startPage / FlashDevice::PAGES_PER_BLOCK;
        uint32_t blockOffset = startPage % FlashDevice::PAGES_PER_BLOCK;

        // Simple tracking: just count garbage pages per block
        if (blockId < blockGarbageMap_.size()) {
            blockGarbageMap_[blockId] += std::min(pageCount, 
                FlashDevice::PAGES_PER_BLOCK - blockOffset);
            totalGarbagePages_ += pageCount;
        }
    }

    // Get blocks that exceed garbage threshold and are candidates for collection
    std::vector<uint32_t> getBlocksForCollection() {
        std::vector<uint32_t> result;
        uint32_t threshold = (FlashDevice::PAGES_PER_BLOCK * config_.gcThresholdPercent) / 100;

        for (uint32_t i = 0; i < blockGarbageMap_.size(); ++i) {
            if (blockGarbageMap_[i] >= threshold) {
                result.push_back(i);
            }
        }

        return result;
    }

    // Perform garbage collection on a specific block:
    // 1. Scan for still-valid nodes
    // 2. Copy valid nodes to new location
    // 3. Erase old block
    bool collectGarbageBlock(uint32_t blockId) {
        if (blockId >= blockGarbageMap_.size() || !flash_) {
            return false;
        }

        // In a full implementation, we would:
        // 1. Read all pages in the block
        // 2. Check their validity (via journal or metadata)
        // 3. Copy valid pages to new location
        // 4. Erase the block
        // 5. Update all references to moved pages

        // For now, just simulate the erase
        if (flash_->eraseBlock(blockId)) {
            blockGarbageMap_[blockId] = 0;
            return true;
        }

        return false;
    }

    // Run full GC pass
    uint32_t runGarbageCollection() {
        auto candidates = getBlocksForCollection();
        uint32_t blocksCollected = 0;

        for (uint32_t blockId : candidates) {
            if (collectGarbageBlock(blockId)) {
                blocksCollected++;
            }
        }

        return blocksCollected;
    }

    // Get statistics
    uint32_t getTotalGarbagePages() const { return totalGarbagePages_; }
    
    double getAverageGarbageRatio() const {
        if (blockGarbageMap_.empty()) return 0.0;
        uint32_t totalGarbage = 0;
        for (uint32_t garbage : blockGarbageMap_) {
            totalGarbage += garbage;
        }
        return (double)totalGarbage / (blockGarbageMap_.size() * FlashDevice::PAGES_PER_BLOCK);
    }

    void resetStatistics() {
        std::fill(blockGarbageMap_.begin(), blockGarbageMap_.end(), 0);
        totalGarbagePages_ = 0;
    }

private:
    FlashDevice* flash_;
    TNCConfig config_;
    uint32_t totalGarbagePages_;
    std::vector<uint32_t> blockGarbageMap_;  // Garbage pages per block
};

/**
 * TNC Manager - Orchestrates the complete TNC system
 * 
 * Combines:
 * - TNC tree with lazy loading and dirty node tracking
 * - Journal for power loss recovery
 * - Garbage collection for space reclamation
 * - Automatic commit/eviction based on memory pressure
 */
template<typename K, typename V>
class TNCManager {
public:
    using TNCTreeType = TNCTree<K, V>;
    using JournalType = TNCJournal<K, V>;

    TNCManager(FlashDevice* flash, const TNCConfig& config = TNCConfig())
        : flash_(flash), config_(config),
          tree_(flash), journal_(flash), gc_(flash, config),
          gcThread_(nullptr), stopGC_(false)
    {
        if (config_.enableJournal) {
            journal_.init();
        }
    }

    ~TNCManager() {
        stopGC_ = true;
        if (gcThread_) {
            WaitForSingleObject(gcThread_, INFINITE);
            CloseHandle(gcThread_);
        }
    }

    // Initialize from flash (load existing tree or create new)
    bool initialize(uint32_t existingRootAddr = INVALID_FLASH_ADDR) {
        if (config_.enableGarbageCollection) {
            stopGC_ = false;
            gcThread_ = CreateThread(nullptr, 0, gcThreadProc, this, 0, nullptr);
            if (!gcThread_) return false;
        }

        if (config_.enableJournal) {
            // Try to recover from journal
            typename JournalType::RecoveryData recoveryData;
            if (journal_.scanRecoveryData(recoveryData)) {
                if (recoveryData.lastCommitRootAddr != INVALID_FLASH_ADDR) {
                    existingRootAddr = recoveryData.lastCommitRootAddr;
                }
                // In a full implementation, replay all leaf writes and deletions
            }
        }

        return true;
    }

    // Search
    std::experimental::optional<V> search(const K& key, const std::wstring& tiebreak) {
        return tree_.search(key, tiebreak);
    }

    // Insert with automatic commit on pressure
    void insert(const K& key, const std::wstring& tiebreak, const V& value) {
        tree_.insert(key, tiebreak, value);
        checkAutoCommit();
        checkAutoEvict();
    }

    // Delete with automatic commit on pressure
    bool remove(const K& key, const std::wstring& tiebreak) {
        bool found = tree_.remove(key, tiebreak);
        if (found) {
            checkAutoCommit();
            checkAutoEvict();
        }
        return found;
    }

    // Explicit commit with journal logging
    void commit() {
        tree_.commit();

        if (config_.enableJournal) {
            // Record commit to journal
            std::vector<uint32_t> activeBudAreas;  // In real impl, track actual BUD areas
            journal_.recordCommit(0, activeBudAreas);  // 0 = would be actual root address
        }
    }

    // Evict clean nodes on memory pressure
    void evictClean() {
        uint32_t targetBytes = tree_.getMemoryUsage() / 2;  // Free 50% of current usage
        tree_.evictCleanNodes(targetBytes);
    }

    // Garbage collection
    uint32_t runGarbageCollection() {
        return gc_.runGarbageCollection();
    }

    // Statistics
    size_t size() const { return tree_.size(); }
    int height() const { return tree_.height(); }
    uint32_t memoryUsage() const { return tree_.getMemoryUsage(); }
    uint32_t dirtyNodeCount() const { return tree_.getDirtyNodeCount(); }
    double gcRatio() const { return gc_.getAverageGarbageRatio(); }

    // Access for snapshot/visualization
    typename TNCTreeType::NodeSnapshot snapshot() const {
        return tree_.snapshot();
    }

    // Shutdown and save state
    bool shutdown() {
        stopGC_ = true;
        if (gcThread_) {
            WaitForSingleObject(gcThread_, 5000);
            CloseHandle(gcThread_);
            gcThread_ = nullptr;
        }

        // Final commit
        commit();

        if (config_.enableJournal) {
            journal_.clearJournal();
        }

        return true;
    }

    // Set visualizer callbacks
    void setCallbacks(std::function<void(TNCSplitEvent)> onSplit,
                      std::function<void(TNCMergeEvent)> onMerge,
                      std::function<void(TNCSearchEvent)> onSearch,
                      std::function<void(TNCCommitEvent)> onCommit) {
        tree_.onSplit = onSplit;
        tree_.onMerge = onMerge;
        tree_.onSearch = onSearch;
        tree_.onCommit = onCommit;
    }

private:
    FlashDevice* flash_;
    TNCConfig config_;
    TNCTreeType tree_;
    JournalType journal_;
    TNCGarbageCollector gc_;
    HANDLE gcThread_;
    volatile bool stopGC_;

    void checkAutoCommit() {
        uint32_t dirtyCount = tree_.getDirtyNodeCount();
        uint32_t memUsage = tree_.getMemoryUsage();

        if (dirtyCount >= config_.commitThreshold ||
            memUsage >= config_.memoryCommitThreshold) {
            commit();
        }
    }

    void checkAutoEvict() {
        uint32_t memUsage = tree_.getMemoryUsage();
        if (memUsage >= config_.memoryEvictionThreshold) {
            evictClean();
        }
    }

    static DWORD WINAPI gcThreadProc(LPVOID param) {
        TNCManager* self = reinterpret_cast<TNCManager*>(param);
        
        while (!self->stopGC_) {
            if (self->config_.enableGarbageCollection) {
                self->runGarbageCollection();
            }
            Sleep(self->config_.gcIntervalMs);
        }
        
        return 0;
    }
};

#endif // TNC_MANAGER_H
