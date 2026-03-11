#pragma once
#ifndef VISUALIZER_H
#define VISUALIZER_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "../bplustree/bplustree.h"
#include "../models/file_record.h"
#include <set>
#include <string>
#include <vector>

/*
 * Visualizer
 * Custom GDI-painted Win32 panel that renders the active B+ Tree.
 *
 * Features:
 *  - Nodes drawn as rounded rectangles with keys displayed
 *  - Leaf-to-leaf arrows showing the linked list
 *  - Animated splits (promoted key in orange, 400ms)
 *  - Animated merges (nodes slide together, 400ms)
 *  - Search highlight: traversed nodes in blue
 *  - Mouse-wheel zoom, click-drag pan
 *  - Tree selector: Name / Size / Date (3 radio buttons)
 *  - Double-buffer rendering via WM_PAINT + BitBlt
 */
class Visualizer {
public:
    enum class ActiveTree { Name = 0, Size = 1, Date = 2 };

    Visualizer();
    ~Visualizer();

    // Create the child window.  parent = main window handle.
    bool create(HWND parent, int x, int y, int width, int height, HINSTANCE hInst);
    void destroy();

    HWND hwnd() const { return hwnd_; }
    void resize(int x, int y, int width, int height);

    // Called when a split has occurred on the active tree.
    void notifySplit(void* nodePtr, int promotedKeyIdx);
    // Called when a merge has occurred.
    void notifyMerge(void* leftPtr, void* rightPtr);
    // Called after a search; nodePtr list is highlighted in blue.
    void notifySearch(const std::vector<void*>& traversedNodes);

    // The GUI calls this to switch which tree is displayed.
    void setActiveTree(ActiveTree t);
    ActiveTree activeTree() const { return activeTree_; }

    // Snapshots to render are provided by the main window.
    // K can be std::wstring (name) or uint64_t (size/date).
    // We use a type-erased snapshot format.
    struct NodeDraw {
        bool              isLeaf;
        int               numKeys;
        std::vector<std::wstring> keyStrings; // formatted for display
        bool              hasNext;
        void*             nodePtr;
        // Screen-space rect assigned during layout
        RECT              rect;
        std::vector<NodeDraw*> childPtrs; // raw pointers into a flat list
    };

    // Trigger a repaint with fresh snapshot data
    void refresh(const std::vector<NodeDraw>& nodes, const std::vector<int>& rootIndices);

    // Window procedure (static, dispatches to instance)
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    // Animation timer ID
    static constexpr UINT TIMER_ANIM = 1001;
    static constexpr int  ANIM_STEP_MS = 33; // ~30 FPS

private:
    HWND    hwnd_       = nullptr;
    HWND    parent_     = nullptr;
    HINSTANCE hInst_    = nullptr;
    ActiveTree activeTree_ = ActiveTree::Name;

    // Pan / zoom state
    float   zoom_    = 1.0f;
    int     panX_    = 0;
    int     panY_    = 0;
    bool    dragging_ = false;
    POINT   dragStart_ = {0,0};
    int     dragPanX_ = 0;
    int     dragPanY_ = 0;

    // Snapshot of nodes to draw (rebuilt on refresh())
    std::vector<NodeDraw> nodes_;
    std::vector<int>      rootIndices_;

    // Highlight state
    std::set<void*> searchHighlight_;   // blue nodes (search traversal)
    void*           splitHighlight_ = nullptr;  // orange (split)
    void*           mergeHighlight_ = nullptr;  // purple (merge)
    int             animTicks_ = 0;
    int             animDuration_ = 12; // 12 * 33ms ≈ 400ms

    // Selector button rects (drawn manually in top bar)
    RECT btnName_, btnSize_, btnDate_;

    // Off-screen buffer for double-buffering
    HBITMAP offBmp_  = nullptr;
    HDC     offDC_   = nullptr;
    int     offW_    = 0;
    int     offH_    = 0;

    void ensureOffscreen(int w, int h);
    void paint(HDC dc, int clientW, int clientH);
    void layoutNodes();
    void drawNode(HDC dc, const NodeDraw& n, const RECT& viewRect);
    void drawArrows(HDC dc);
    void drawSelectors(HDC dc, int clientW);
    static void roundRect(HDC dc, const RECT& r, int rx, int ry,
                          COLORREF fill, COLORREF border);
    static std::wstring formatKey(const std::wstring& k);

    void onMouseWheel(int delta);
    void onLButtonDown(int x, int y);
    void onLButtonUp(int x, int y);
    void onMouseMove(int x, int y);
    void onTimer();
    void onPaint();
    void onSize(int w, int h);

    // Layout helpers
    struct LayoutLevel {
        std::vector<int> nodeIndices; // indices into nodes_
    };
    std::vector<LayoutLevel> levels_;
    void buildLevels();
    static constexpr int NODE_W       = 160;
    static constexpr int NODE_H       = 48;
    static constexpr int LEVEL_GAP_Y  = 80;
    static constexpr int NODE_GAP_X   = 20;
    static constexpr int TOP_BAR_H    = 36;
};

#endif // VISUALIZER_H
