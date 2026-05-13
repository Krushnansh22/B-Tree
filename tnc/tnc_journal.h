#pragma once
#ifndef TNC_JOURNAL_H
#define TNC_JOURNAL_H

#include <cstdint>
#include <vector>
#include <string>
#include <cstring>
#include <ctime>
#include <windows.h>
#include "../filesystem/flash_device.h"

/**
 * TNC Journal - Power Loss Safety for Tree Node Cache
 * 
 * The journal records:
 * 1. BUD (Block Update Descriptor) allocations for leaf node storage
 * 2. Node deletion records
 * 3. Commit checkpoints after successful flush of dirty nodes
 * 
 * Recovery procedure:
 * 1. Load the last successfully committed B+ tree from flash
 * 2. Scan the journal from the last commit entry forward
 * 3. Replay all insertions and deletions recorded in the journal
 */

#pragma pack(push, 1)

// Journal entry types
enum class JournalEntryType : uint32_t {
    COMMIT         = 0x434F4D4D,  // "COMM" - marks successful commit
    BUD_ALLOC      = 0x42554441,  // "BUDA" - BUD area allocation
    NODE_DELETE    = 0x4E4F4445,  // "NODE" - node was deleted
    LEAF_WRITE     = 0x4C454146   // "LEAF" - leaf node written
};

struct JournalEntryHeader {
    JournalEntryType type;
    uint32_t length;          // Total length of entry (including this header)
    uint32_t checksum;        // Simple checksum for corruption detection
};

struct CommitEntry {
    JournalEntryHeader header;
    uint32_t rootFlashAddr;   // Pointer to root node on flash
    uint64_t timestamp;       // Commit timestamp
    uint32_t numBudAreas;     // Number of active BUD areas after this commit
};

struct BudAllocEntry {
    JournalEntryHeader header;
    uint32_t blockId;         // Flash block ID
    uint32_t budAreaStart;    // Starting page in this block
    uint32_t budAreaSize;     // Number of pages allocated for leaves
};

struct NodeDeleteEntry {
    JournalEntryHeader header;
    uint32_t nodeFlashAddr;   // Flash address of deleted node
    uint32_t nodeSize;        // Size of deleted node in pages
};

struct LeafWriteEntry {
    JournalEntryHeader header;
    uint32_t leafFlashAddr;   // Flash address where leaf was written
    uint32_t leafSize;        // Size in pages
};

#pragma pack(pop)

template<typename K, typename V>
class TNCJournal {
public:
    static constexpr uint32_t JOURNAL_BLOCK_ID = 0;  // Reserve block 0 for journal
    static constexpr uint32_t JOURNAL_MAX_ENTRIES = 10000;

    TNCJournal(FlashDevice* flash) 
        : flash_(flash), journalPageStart_(0), journalPageCount_(0), 
          currentEntry_(0), lastCommitOffset_(0)
    {
    }

    // Initialize journal storage. Allocate dedicated flash space for journal.
    bool init() {
        if (!flash_) return false;
        // Use pages 0-255 of block 0 as journal (if block size allows)
        journalPageStart_ = 0;
        journalPageCount_ = FlashDevice::PAGES_PER_BLOCK;  // One block for journal
        return true;
    }

    // Record a commit checkpoint
    bool recordCommit(uint32_t rootFlashAddr, const std::vector<uint32_t>& activeBudAreas) {
        if (currentEntry_ >= JOURNAL_MAX_ENTRIES) {
            return false;  // Journal full
        }

        CommitEntry entry;
        entry.header.type = JournalEntryType::COMMIT;
        entry.header.length = sizeof(CommitEntry);
        entry.rootFlashAddr = rootFlashAddr;
        entry.timestamp = static_cast<uint64_t>(time(nullptr));
        entry.numBudAreas = static_cast<uint32_t>(activeBudAreas.size());

        entry.header.checksum = computeChecksum(&entry, sizeof(CommitEntry));

        if (!writeEntry(&entry.header, sizeof(CommitEntry))) {
            return false;
        }

        // Store active BUD areas following the commit entry
        for (uint32_t budAddr : activeBudAreas) {
            uint32_t addr = budAddr;
            if (!flash_->writePage(journalPageStart_ + currentEntry_, &addr)) {
                return false;
            }
            currentEntry_++;
        }

        lastCommitOffset_ = currentEntry_;
        return true;
    }

    // Record a new BUD area allocation
    bool recordBudAllocation(uint32_t blockId, uint32_t budAreaStart, uint32_t budAreaSize) {
        BudAllocEntry entry;
        entry.header.type = JournalEntryType::BUD_ALLOC;
        entry.header.length = sizeof(BudAllocEntry);
        entry.blockId = blockId;
        entry.budAreaStart = budAreaStart;
        entry.budAreaSize = budAreaSize;
        entry.header.checksum = computeChecksum(&entry, sizeof(BudAllocEntry));

        return writeEntry(&entry.header, sizeof(BudAllocEntry));
    }

    // Record a node deletion (marks old location as garbage)
    bool recordNodeDeletion(uint32_t nodeFlashAddr, uint32_t nodeSize) {
        NodeDeleteEntry entry;
        entry.header.type = JournalEntryType::NODE_DELETE;
        entry.header.length = sizeof(NodeDeleteEntry);
        entry.nodeFlashAddr = nodeFlashAddr;
        entry.nodeSize = nodeSize;
        entry.header.checksum = computeChecksum(&entry, sizeof(NodeDeleteEntry));

        return writeEntry(&entry.header, sizeof(NodeDeleteEntry));
    }

    // Record a leaf node write to BUD area
    bool recordLeafWrite(uint32_t leafFlashAddr, uint32_t leafSize) {
        LeafWriteEntry entry;
        entry.header.type = JournalEntryType::LEAF_WRITE;
        entry.header.length = sizeof(LeafWriteEntry);
        entry.leafFlashAddr = leafFlashAddr;
        entry.leafSize = leafSize;
        entry.header.checksum = computeChecksum(&entry, sizeof(LeafWriteEntry));

        return writeEntry(&entry.header, sizeof(LeafWriteEntry));
    }

    // Scan journal and collect all entries since last commit
    struct RecoveryData {
        uint32_t lastCommitRootAddr;
        uint64_t lastCommitTime;
        std::vector<uint32_t> activeBudAreas;
        std::vector<std::pair<uint32_t, uint32_t>> leafWrites;  // (addr, size)
        std::vector<std::pair<uint32_t, uint32_t>> deletedNodes; // (addr, size)
    };

    bool scanRecoveryData(RecoveryData& outData) {
        std::vector<uint8_t> pageBuffer(FlashDevice::PAGE_SIZE);
        uint32_t offset = 0;

        while (offset < currentEntry_ * FlashDevice::PAGE_SIZE) {
            uint32_t pageIdx = journalPageStart_ + (offset / FlashDevice::PAGE_SIZE);
            if (!flash_->readPage(pageIdx, pageBuffer.data())) {
                return false;
            }

            JournalEntryHeader* hdr = reinterpret_cast<JournalEntryHeader*>(pageBuffer.data());
            
            if (hdr->type == JournalEntryType::COMMIT) {
                CommitEntry* ce = reinterpret_cast<CommitEntry*>(pageBuffer.data());
                outData.lastCommitRootAddr = ce->rootFlashAddr;
                outData.lastCommitTime = ce->timestamp;
                outData.activeBudAreas.clear();

                // Read following BUD addresses
                for (uint32_t i = 0; i < ce->numBudAreas; ++i) {
                    offset += FlashDevice::PAGE_SIZE;
                    uint32_t budAddr = 0;
                    if (offset / FlashDevice::PAGE_SIZE < currentEntry_) {
                        pageIdx = journalPageStart_ + (offset / FlashDevice::PAGE_SIZE);
                        std::vector<uint8_t> budBuf(FlashDevice::PAGE_SIZE);
                        if (!flash_->readPage(pageIdx, budBuf.data())) return false;
                        std::memcpy(&budAddr, budBuf.data(), sizeof(budAddr));
                        outData.activeBudAreas.push_back(budAddr);
                    }
                }
            } else if (hdr->type == JournalEntryType::LEAF_WRITE) {
                LeafWriteEntry* le = reinterpret_cast<LeafWriteEntry*>(pageBuffer.data());
                outData.leafWrites.push_back({le->leafFlashAddr, le->leafSize});
            } else if (hdr->type == JournalEntryType::NODE_DELETE) {
                NodeDeleteEntry* de = reinterpret_cast<NodeDeleteEntry*>(pageBuffer.data());
                outData.deletedNodes.push_back({de->nodeFlashAddr, de->nodeSize});
            }

            offset += FlashDevice::PAGE_SIZE;
        }

        return true;
    }

    // Clear journal (call after successful recovery or periodic cleanup)
    bool clearJournal() {
        if (!flash_) return false;
        // Erase the journal block
        if (!flash_->eraseBlock(JOURNAL_BLOCK_ID)) {
            return false;
        }
        currentEntry_ = 0;
        lastCommitOffset_ = 0;
        return true;
    }

    uint32_t getLastCommitOffset() const { return lastCommitOffset_; }
    uint32_t getCurrentEntry() const { return currentEntry_; }

private:
    FlashDevice* flash_;
    uint32_t journalPageStart_;
    uint32_t journalPageCount_;
    uint32_t currentEntry_;        // Current write position in pages
    uint32_t lastCommitOffset_;    // Position of last successful commit

    bool writeEntry(JournalEntryHeader* entry, uint32_t entrySize) {
        uint32_t pagesNeeded = (entrySize + FlashDevice::PAGE_SIZE - 1) / FlashDevice::PAGE_SIZE;
        if (currentEntry_ + pagesNeeded > journalPageCount_) {
            return false;  // No space in journal
        }

        std::vector<uint8_t> pageBuffer(FlashDevice::PAGE_SIZE, 0xFF);
        std::memcpy(pageBuffer.data(), entry, entrySize);

        for (uint32_t i = 0; i < pagesNeeded; ++i) {
            uint32_t pageIdx = journalPageStart_ + currentEntry_ + i;
            if (!flash_->writePage(pageIdx, pageBuffer.data() + i * FlashDevice::PAGE_SIZE)) {
                return false;
            }
        }

        currentEntry_ += pagesNeeded;
        return true;
    }

    uint32_t computeChecksum(void* data, uint32_t size) {
        uint32_t checksum = 0;
        uint8_t* bytes = reinterpret_cast<uint8_t*>(data);
        for (uint32_t i = 0; i < size; ++i) {
            checksum = ((checksum << 1) | (checksum >> 31)) ^ bytes[i];
        }
        return checksum;
    }
};

#endif // TNC_JOURNAL_H
