#include "flash_device.h"
#include <iostream>
#include <vector>

FlashDevice::FlashDevice() 
    : fileHandle_(INVALID_HANDLE_VALUE), numBlocks_(0),
      eraseCount_(0), writeCount_(0), readCount_(0) 
{}

FlashDevice::~FlashDevice() {
    unmount();
}

bool FlashDevice::checkHandle() const {
    return fileHandle_ != INVALID_HANDLE_VALUE;
}

bool FlashDevice::format(const std::wstring& filename, uint32_t numBlocks) {
    unmount();
    
    fileHandle_ = CreateFileW(filename.c_str(), GENERIC_READ | GENERIC_WRITE,
                              0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (!checkHandle()) return false;

    numBlocks_ = numBlocks;
    
    // Write 0xFF to everything
    std::vector<uint8_t> blockBuffer(BLOCK_SIZE, 0xFF);
    DWORD bytesWritten = 0;
    
    for (uint32_t i = 0; i < numBlocks_; ++i) {
        if (!WriteFile(fileHandle_, blockBuffer.data(), BLOCK_SIZE, &bytesWritten, NULL) || bytesWritten != BLOCK_SIZE) {
            unmount();
            return false;
        }
    }
    
    FlushFileBuffers(fileHandle_);
    resetCounters();
    return true;
}

bool FlashDevice::mount(const std::wstring& filename) {
    unmount();
    
    fileHandle_ = CreateFileW(filename.c_str(), GENERIC_READ | GENERIC_WRITE,
                              0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (!checkHandle()) return false;

    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(fileHandle_, &fileSize)) {
        unmount();
        return false;
    }

    if (fileSize.QuadPart % BLOCK_SIZE != 0) {
        // Invalid file size for this geometry
        unmount();
        return false;
    }

    numBlocks_ = static_cast<uint32_t>(fileSize.QuadPart / BLOCK_SIZE);
    resetCounters();
    return true;
}

void FlashDevice::unmount() {
    if (checkHandle()) {
        FlushFileBuffers(fileHandle_);
        CloseHandle(fileHandle_);
        fileHandle_ = INVALID_HANDLE_VALUE;
        numBlocks_ = 0;
    }
}

bool FlashDevice::readPage(uint32_t pageId, void* buffer) {
    if (!checkHandle() || pageId >= (numBlocks_ * PAGES_PER_BLOCK)) return false;

    LARGE_INTEGER offset;
    offset.QuadPart = static_cast<LONGLONG>(pageId) * PAGE_SIZE;
    
    if (!SetFilePointerEx(fileHandle_, offset, NULL, FILE_BEGIN)) return false;

    DWORD bytesRead = 0;
    if (!ReadFile(fileHandle_, buffer, PAGE_SIZE, &bytesRead, NULL) || bytesRead != PAGE_SIZE) {
        return false;
    }

    readCount_++;
    return true;
}

bool FlashDevice::isPageErased(uint32_t pageId) {
    std::vector<uint8_t> buffer(PAGE_SIZE);
    if (!readPage(pageId, buffer.data())) return false;
    // We don't want to increment readCount_ just for internal check
    readCount_--; 
    
    for (uint32_t i = 0; i < PAGE_SIZE; ++i) {
        if (buffer[i] != 0xFF) return false;
    }
    return true;
}

bool FlashDevice::writePage(uint32_t pageId, const void* buffer) {
    if (!checkHandle() || pageId >= (numBlocks_ * PAGES_PER_BLOCK)) return false;

    // Simulate Flash limitation: page must be erased before writing
    // In real flash, we can only flip 1s to 0s. Writing to an unerased page without an erase block
    // corrupts data. We strictly enforce that the page is fully 0xFF.
    if (!isPageErased(pageId)) {
        std::cerr << "FlashDevice Error: Attempted to write to un-erased page " << pageId << std::endl;
        return false; 
    }

    LARGE_INTEGER offset;
    offset.QuadPart = static_cast<LONGLONG>(pageId) * PAGE_SIZE;
    if (!SetFilePointerEx(fileHandle_, offset, NULL, FILE_BEGIN)) return false;

    DWORD bytesWritten = 0;
    if (!WriteFile(fileHandle_, buffer, PAGE_SIZE, &bytesWritten, NULL) || bytesWritten != PAGE_SIZE) {
        return false;
    }

    writeCount_++;
    return true;
}

bool FlashDevice::eraseBlock(uint32_t blockId) {
    if (!checkHandle() || blockId >= numBlocks_) return false;

    LARGE_INTEGER offset;
    offset.QuadPart = static_cast<LONGLONG>(blockId) * BLOCK_SIZE;
    if (!SetFilePointerEx(fileHandle_, offset, NULL, FILE_BEGIN)) return false;

    std::vector<uint8_t> blockBuffer(BLOCK_SIZE, 0xFF);
    DWORD bytesWritten = 0;
    
    if (!WriteFile(fileHandle_, blockBuffer.data(), BLOCK_SIZE, &bytesWritten, NULL) || bytesWritten != BLOCK_SIZE) {
        return false;
    }

    eraseCount_++;
    return true;
}

bool FlashDevice::flush() {
    if (!checkHandle()) return false;
    return FlushFileBuffers(fileHandle_) != 0;
}
