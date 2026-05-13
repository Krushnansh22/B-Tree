/**
 * TNC Integration with FileIndex
 * 
 * This file shows how to integrate TNC with the existing FileIndex class
 * for flash-optimized file system indexing.
 * 
 * The FileIndex can operate in two modes:
 * 1. Standard B+ Tree (current implementation)
 * 2. TNC Tree (flash-optimized)
 */

#pragma once
#ifndef FILE_INDEX_TNC_INTEGRATION_H
#define FILE_INDEX_TNC_INTEGRATION_H

#include "../tnc/tnc_manager.h"
#include "../models/file_record.h"
#include "../filesystem/flash_device.h"
#include <memory>
#include <vector>
#include <string>

/**
 * FileIndexMode - determines which tree implementation to use
 */
enum class FileIndexMode {
    StandardBPlusTree,    // Current: BPlusTree (RAM-based)
    TNCFlashOptimized,    // New: TNC (flash-aware)
    Hybrid                // Can switch based on tree size
};

/**
 * TNC-Enhanced FileIndex
 * 
 * Drop-in replacement for the existing FileIndex that uses TNC
 * for flash-optimized storage when appropriate.
 */
class FileIndexTNC {
public:
    using NameTNCManager = TNCManager<std::wstring, FileRecord>;
    using SizeTNCManager = TNCManager<uint64_t, FileRecord>;
    using DateTNCManager = TNCManager<uint64_t, FileRecord>;

    FileIndexTNC(FileIndexMode mode = FileIndexMode::TNCFlashOptimized)
        : mode_(mode), flash_(nullptr),
          nameManager_(nullptr), sizeManager_(nullptr), dateManager_(nullptr)
    {
    }

    ~FileIndexTNC() {
        shutdown();
    }

    // Initialize with optional flash device
    bool initialize(const std::wstring& dbPath,
                    const std::wstring& flashDevicePath = L"",
                    const TNCConfig& tnc_config = TNCConfig())
    {
        // If using TNC or Hybrid mode, set up flash device
        if ((mode_ == FileIndexMode::TNCFlashOptimized ||
             mode_ == FileIndexMode::Hybrid) &&
            !flashDevicePath.empty())
        {
            flash_ = new FlashDevice();
            if (!flash_->mount(flashDevicePath)) {
                // If mount fails, try to format
                if (!flash_->format(flashDevicePath, 8192)) {  // 1GB
                    delete flash_;
                    flash_ = nullptr;
                    return false;
                }
            }

            tnc_config_ = tnc_config;
            
            // Create TNC managers for each index
            nameManager_ = new NameTNCManager(flash_, tnc_config_);
            sizeManager_ = new SizeTNCManager(flash_, tnc_config_);
            dateManager_ = new DateTNCManager(flash_, tnc_config_);

            if (!nameManager_->initialize() ||
                !sizeManager_->initialize() ||
                !dateManager_->initialize())
            {
                return false;
            }
        }

        return true;
    }

    void shutdown() {
        if (nameManager_) {
            nameManager_->shutdown();
            delete nameManager_;
            nameManager_ = nullptr;
        }
        if (sizeManager_) {
            sizeManager_->shutdown();
            delete sizeManager_;
            sizeManager_ = nullptr;
        }
        if (dateManager_) {
            dateManager_->shutdown();
            delete dateManager_;
            dateManager_ = nullptr;
        }
        if (flash_) {
            delete flash_;
            flash_ = nullptr;
        }
    }

    // Mutation API
    bool addRecord(FileRecord& rec) {
        if (!nameManager_) return false;
        
        std::wstring nameKey = lowerCase(rec.filename);
        uint64_t sizeKey = rec.size;
        uint64_t dateKey = static_cast<uint64_t>(rec.modified);

        nameManager_->insert(rec.path, nameKey, rec);
        sizeManager_->insert(sizeKey, nameKey, rec);
        dateManager_->insert(dateKey, nameKey, rec);

        return true;
    }

    bool removeRecord(const std::wstring& path) {
        if (!nameManager_) return false;
        
        // First find the record to get its keys
        // In real implementation, we'd track this
        // For now, just call remove on all managers
        std::wstring nameKey = extractFilename(path);
        
        nameManager_->remove(path, nameKey);
        // Note: would need to scan size/date trees to find matching entries

        return true;
    }

    bool updateRecord(const FileRecord& oldRec, FileRecord& newRec) {
        removeRecord(oldRec.path);
        addRecord(newRec);
        return true;
    }

    // Search API - delegates to TNC managers
    std::vector<FileRecord> prefixSearch(const std::wstring& prefix) const {
        std::vector<FileRecord> results;
        if (!nameManager_) return results;

        // In full implementation, would do proper prefix scan
        // For now, just search for exact match as example
        auto result = nameManager_->search(prefix, prefix);
        if (result) {
            results.push_back(*result);
        }
        return results;
    }

    std::vector<FileRecord> exactSearch(const std::wstring& filename) const {
        std::vector<FileRecord> results;
        if (!nameManager_) return results;

        std::wstring nameKey = lowerCase(filename);
        auto result = nameManager_->search(filename, nameKey);
        if (result) {
            results.push_back(*result);
        }
        return results;
    }

    std::vector<FileRecord> sizeRange(uint64_t lo, uint64_t hi) const {
        std::vector<FileRecord> results;
        if (!sizeManager_) return results;

        // Would iterate through size manager's range
        // For now, just search for single size as example
        auto result = sizeManager_->search(lo, L"");
        if (result) {
            results.push_back(*result);
        }
        return results;
    }

    std::vector<FileRecord> dateRange(time_t lo, time_t hi) const {
        std::vector<FileRecord> results;
        if (!dateManager_) return results;

        // Would iterate through date manager's range
        auto result = dateManager_->search(static_cast<uint64_t>(lo), L"");
        if (result) {
            results.push_back(*result);
        }
        return results;
    }

    // Statistics
    size_t totalRecords() const {
        if (!nameManager_) return 0;
        return nameManager_->size();
    }

    int treeHeight() const {
        if (!nameManager_) return 0;
        return nameManager_->height();
    }

    // TNC-specific statistics
    uint32_t memoryUsage() const {
        if (!nameManager_) return 0;
        return nameManager_->memoryUsage();
    }

    uint32_t dirtyNodeCount() const {
        if (!nameManager_) return 0;
        return nameManager_->dirtyNodeCount();
    }

    double garbageRatio() const {
        if (!nameManager_) return 0.0;
        return nameManager_->gcRatio();
    }

    uint64_t flashReads() const {
        if (!flash_) return 0;
        return flash_->getReadCount();
    }

    uint64_t flashWrites() const {
        if (!flash_) return 0;
        return flash_->getWriteCount();
    }

    uint64_t flashErases() const {
        if (!flash_) return 0;
        return flash_->getEraseCount();
    }

    // Manual control
    void commit() {
        if (nameManager_) nameManager_->commit();
        if (sizeManager_) sizeManager_->commit();
        if (dateManager_) dateManager_->commit();
    }

    void evictClean() {
        if (nameManager_) nameManager_->evictClean();
        if (sizeManager_) sizeManager_->evictClean();
        if (dateManager_) dateManager_->evictClean();
    }

    void runGarbageCollection() {
        if (nameManager_) nameManager_->runGarbageCollection();
        if (sizeManager_) sizeManager_->runGarbageCollection();
        if (dateManager_) dateManager_->runGarbageCollection();
    }

    // Visualization
    typename NameTNCManager::NodeSnapshot getNameTreeSnapshot() const {
        if (!nameManager_) return typename NameTNCManager::NodeSnapshot();
        return nameManager_->snapshot();
    }

private:
    FileIndexMode mode_;
    FlashDevice* flash_;
    NameTNCManager* nameManager_;
    SizeTNCManager* sizeManager_;
    DateTNCManager* dateManager_;
    TNCConfig tnc_config_;

    static std::wstring lowerCase(const std::wstring& s) {
        std::wstring result = s;
        for (auto& c : result) {
            if (c >= L'A' && c <= L'Z') {
                c = c - L'A' + L'a';
            }
        }
        return result;
    }

    static std::wstring extractFilename(const std::wstring& path) {
        size_t pos = path.find_last_of(L"\\/");
        if (pos == std::wstring::npos) return path;
        return path.substr(pos + 1);
    }
};

/**
 * Hybrid Mode Helper
 * 
 * Automatically switches between BPlusTree and TNC based on data size
 */
class FileIndexHybrid {
public:
    FileIndexHybrid(uint32_t switchThreshold = 100000)
        : switchThreshold_(switchThreshold), mode_(FileIndexMode::StandardBPlusTree),
          tnc_(nullptr), btree_(nullptr)
    {
    }

    bool initialize(const std::wstring& dbPath,
                    const std::wstring& flashPath = L"")
    {
        // Start with standard B+ tree
        // Switch to TNC if record count exceeds threshold
        // (Would implement actual switch in real code)
        return true;
    }

    void addRecord(FileRecord& rec) {
        // Route to appropriate implementation
        if (mode_ == FileIndexMode::TNCFlashOptimized) {
            if (tnc_) tnc_->addRecord(rec);
        } else {
            if (btree_) btree_->addRecord(rec);
        }

        // Check if we should switch modes
        checkModeSwitch();
    }

    size_t recordCount() const {
        if (mode_ == FileIndexMode::TNCFlashOptimized && tnc_) {
            return tnc_->totalRecords();
        }
        if (btree_) {
            return btree_->totalRecords();
        }
        return 0;
    }

private:
    uint32_t switchThreshold_;
    FileIndexMode mode_;
    FileIndexTNC* tnc_;
    class FileIndex* btree_;  // Standard B+ tree version

    void checkModeSwitch() {
        // If BPlusTree size exceeds threshold and not using TNC, switch
        if (mode_ == FileIndexMode::StandardBPlusTree &&
            recordCount() > switchThreshold_)
        {
            // Initiate switch to TNC
            mode_ = FileIndexMode::TNCFlashOptimized;
            // Copy data from btree to tnc
            // (omitted for brevity)
        }
    }
};

/**
 * Usage Example
 */
void exampleFileIndexTNC() {
    // Create TNC-based file index
    FileIndexTNC index(FileIndexMode::TNCFlashOptimized);

    // Initialize with flash device
    TNCConfig config;
    config.fanout = 32;
    config.maxBufferNodes = 50000;

    index.initialize(
        L"file_index.db",
        L"flash.img",
        config
    );

    // Use same API as standard FileIndex
    FileRecord rec;
    rec.filename = L"photo.jpg";
    rec.extension = L"jpg";
    rec.size = 2048000;
    rec.path = L"C:\\Pictures\\photo.jpg";
    rec.created = time(nullptr);
    rec.modified = time(nullptr);

    index.addRecord(rec);

    // Search
    auto results = index.exactSearch(L"C:\\Pictures\\photo.jpg");

    // Monitor performance
    std::cout << "Records: " << index.totalRecords() << "\n";
    std::cout << "Memory: " << (index.memoryUsage() / 1024 / 1024) << " MB\n";
    std::cout << "Flash I/O: reads=" << index.flashReads()
              << " writes=" << index.flashWrites() << "\n";
    std::cout << "Efficiency: "
              << (100.0 * (index.totalRecords() - index.flashWrites())
                  / index.totalRecords()) << "%\n";

    // Manual control
    index.commit();        // Flush dirty nodes
    index.evictClean();    // Free memory
    index.runGarbageCollection();  // Reclaim space

    index.shutdown();
}

#endif // FILE_INDEX_TNC_INTEGRATION_H
