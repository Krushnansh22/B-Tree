#pragma once

#include <windows.h>
#include <commctrl.h>
#include "win_messages.h"

// =======================
// Project headers
// =======================
#include "visualizer.h"
#include "../filesystem/file_manager.h"
#include "../index/file_index.h"
#include "../index/search_engine.h"

#include <memory>
#include <string>
#include <vector>
/*
 * AppWindow
 * Single top-level Win32 window that hosts:
 *   - Menu bar
 *   - Toolbar  (New File / New Folder / Rename / Delete / Search box /
 *               "Open Tree Viewer" button)
 *   - Splitter: left = FolderTreeView, right = FileListView
 *   - Status bar
 *
 * The B+ Tree visualizer lives in its own popup window launched from
 * the toolbar button.  It is owned by AppWindow but is NOT a child pane
 * (so it gets its own taskbar presence and is fully resizable).
 *
 * All user actions flow:  AppWindow → FileManager → FileIndex → Visualizer.
 */
class AppWindow {
public:
    AppWindow();
    ~AppWindow();

    // Entry point: create window and run message loop.
    int run(HINSTANCE hInst, int nCmdShow);

private:
    // ---- Win32 handles ---------------------------------------------------
    HWND        hwnd_        = nullptr;
    HWND        toolbar_     = nullptr;
    HWND        statusBar_   = nullptr;
    HWND        folderTree_  = nullptr;
    HWND        fileList_    = nullptr;
    HWND        searchEdit_  = nullptr;
    HWND        btnOpenTree_ = nullptr;  // "Open Tree" toolbar button (HWND)
    HINSTANCE   hInst_       = nullptr;
    HIMAGELIST  imgListSmall_ = nullptr;

    // ---- Business logic --------------------------------------------------
    std::unique_ptr<Visualizer>   visualizer_;
    std::unique_ptr<FileIndex>    fileIndex_;
    std::unique_ptr<FileManager>  fileManager_;
    std::unique_ptr<SearchEngine> searchEngine_;

    // Current directory shown in ListView
    std::wstring currentDir_;

    // Search debounce
    static constexpr UINT TIMER_SEARCH       = 2001;
    static constexpr int  SEARCH_DEBOUNCE_MS = 300;
    bool         searchActive_    = false;
    std::wstring lastSearchQuery_;

    // ---- Command IDs -----------------------------------------------------
    enum MenuCmd : UINT {
        IDM_FILE_NEW_FILE   = 1001,
        IDM_FILE_NEW_FOLDER = 1002,
        IDM_FILE_EXIT       = 1003,
        IDM_EDIT_RENAME     = 1004,
        IDM_EDIT_DELETE     = 1005,
        IDM_EDIT_MOVE       = 1006,
        IDM_EDIT_PROPERTIES = 1007,
        IDM_EDIT_OPEN       = 1008,
        IDM_VIEW_NAME       = 1010,
        IDM_VIEW_SIZE       = 1011,
        IDM_VIEW_DATE       = 1012,
        IDM_TOOLS_INDEX_DIR = 1020,
        IDM_TOOLS_REINDEX   = 1021,
        IDM_TOOLS_OPEN_TREE = 1022,   // also reachable from menu
        // Toolbar buttons
        IDT_NEW_FILE   = 2001,
        IDT_NEW_FOLDER = 2002,
        IDT_RENAME     = 2003,
        IDT_DELETE     = 2004,
        IDT_OPEN_TREE  = 2005,        // "Open Tree Viewer" toolbar btn
        // Context menu
        IDM_CTX_OPEN       = 3001,
        IDM_CTX_RENAME     = 3002,
        IDM_CTX_DELETE     = 3003,
        IDM_CTX_MOVE       = 3004,
        IDM_CTX_PROPERTIES = 3005,
    };

    // ---- Layout constants ------------------------------------------------
    static constexpr int TOOLBAR_H   = 40;
    static constexpr int STATUS_H    = 24;
    static constexpr int TREE_W_FRAC = 22;   // 22% of client width

    static const wchar_t* WND_CLASS;

    // ---- Win32 dispatch --------------------------------------------------
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handleMessage(UINT msg, WPARAM wp, LPARAM lp);

    // ---- Initialisation --------------------------------------------------
    bool createMainWindow(HINSTANCE hInst, int nCmdShow);
    void createControls();
    void createMenu();
    void createToolbar();
    void createStatusBar();
    void createFolderTree();
    void createFileList();
    void initFileIndex();

    // ---- Layout ----------------------------------------------------------
    void doLayout();

    // ---- Tree viewer popup -----------------------------------------------
    void openTreeViewer();   // spawns or brings to front the popup

    // ---- Navigation ------------------------------------------------------
    void navigateTo(const std::wstring& dir);
    void populateFolderTree(HTREEITEM parent, const std::wstring& dir, int depth);
    void refreshFolderTree();
    void populateListView();
    void populateListViewFromRecords(const std::vector<FileRecord>& recs);
    void refreshVisualizer();
    void updateStatusBar();

    // ---- Commands --------------------------------------------------------
    void cmdNewFile();
    void cmdNewFolder();
    void cmdRename();
    void cmdDelete();
    void cmdMove();
    void cmdOpen();
    void cmdProperties();
    void cmdIndexDirectory();
    void cmdReindex();
    void cmdSort(int col, bool ascending);

    // ---- Search ----------------------------------------------------------
    void onSearchChange();
    void performSearch(const std::wstring& query);
    void clearSearch();

    // ---- Helpers ---------------------------------------------------------
    std::wstring              selectedListViewPath()  const;
    std::wstring              selectedListViewName()  const;
    std::vector<std::wstring> selectedListViewPaths() const;
    FileRecord                selectedListViewRecord() const;

    // ---- Sort state ------------------------------------------------------
    int  sortCol_ = 0;
    bool sortAsc_ = true;

    // ---- B+ Tree order ---------------------------------------------------
    int treeOrderCur_ = 4;
    void rebuildTreesWithOrder(int newOrder);

    // ---- Folder tree item ↔ path mapping ---------------------------------
    struct TreeItemData { std::wstring path; };
    std::vector<std::unique_ptr<TreeItemData>> treeItemData_;

    HTREEITEM addTreeItem(HTREEITEM parent, const std::wstring& text,
                          const std::wstring& path, bool hasChildren);
    void expandTreeItem(HTREEITEM item);

    // ---- Context menu ----------------------------------------------------
    void showContextMenu(int screenX, int screenY);

    // ---- DB path ---------------------------------------------------------
    std::wstring dbPath_;
};

