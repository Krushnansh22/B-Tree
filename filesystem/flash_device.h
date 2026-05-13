#pragma once
#ifndef FLASH_DEVICE_H
#define FLASH_DEVICE_H

#include <string>
#include <vector>
#include <cstdint>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

class FlashDevice {
public:
    static constexpr uint32_t PAGE_SIZE = 4096;          // 4 KB
    static constexpr uint32_t PAGES_PER_BLOCK = 32;      // 128 KB erase block
    static constexpr uint32_t BLOCK_SIZE = PAGE_SIZE * PAGES_PER_BLOCK;

    FlashDevice();
    ~FlashDevice();

    // Format (create or overwrite) the flash simulation file.
    // Fills it with 0xFF.
    bool format(const std::wstring& filename, uint32_t numBlocks);

    // Open an existing flash simulation file.
    bool mount(const std::wstring& filename);
    void unmount();

    // Flash Operations
    bool readPage(uint32_t pageId, void* buffer);
    
    // Writes to a page. Validates that the page is currently 0xFF (erased).
    // Flash does not allow in-place bit flipping from 0 to 1, only 1 to 0.
    // For simplicity, we just require the whole page to be erased before write.
    bool writePage(uint32_t pageId, const void* buffer);

    // Erases an entire block (sets all bytes to 0xFF).
    bool eraseBlock(uint32_t blockId);

    // Sync to disk
    bool flush();

    // Metrics
    uint64_t getEraseCount() const { return eraseCount_; }
    uint64_t getWriteCount() const { return writeCount_; }
    uint64_t getReadCount() const { return readCount_; }
    uint32_t getNumBlocks() const { return numBlocks_; }

    void resetCounters() {
        eraseCount_ = 0;
        writeCount_ = 0;
        readCount_ = 0;
    }

private:
    HANDLE fileHandle_;
    uint32_t numBlocks_;
    
    // Metrics
    uint64_t eraseCount_;
    uint64_t writeCount_;
    uint64_t readCount_;

    bool isPageErased(uint32_t pageId);
    bool checkHandle() const;
};

#endif // FLASH_DEVICE_H
