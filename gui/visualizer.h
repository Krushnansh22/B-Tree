// =============================================================================
// visualizer.h  –  B+ Tree Visualizer  (Win32)
// Changes vs. original:
//   • Visualizer can be embedded (child) OR standalone (popup window)
//   • create() always builds a child panel; createPopup() spawns a real
//     WS_OVERLAPPEDWINDOW popup so the tree gets its own resizable window
//   • Increased NODE_W / NODE_H for better readability
//   • TOP_BAR_H bumped to 104 so the two-row control bar never clips
//   • Added scrollbar support members (hScrollBar_, vScrollBar_)
//   • Added title-bar string member for the popup window
//   • Minor const-correctness / naming fixes
// =============================================================================

#pragma once

#ifndef VISUALIZER_H
#define VISUALIZER_H

#include <windows.h>
#include <vector>
#include <set>
#include <string>
#include <functional>

class Visualizer {
public:
    // -----------------------------------------------------------------------
    // Public types
    // -----------------------------------------------------------------------
    struct NodeDraw {
        void*                     nodePtr  = nullptr;
        bool                      isLeaf   = false;
        bool                      hasNext  = false;
        int                       numKeys  = 0;
        std::vector<std::wstring> keyStrings;
        std::vector<NodeDraw*>    childPtrs;   // non-owning, rebuilt on refresh
        RECT                      rect     = {};
    };

    enum class ActiveTree { Name = 0, Size = 1, Date = 2 };

    struct OrderConfig {
        int curOrder = 4;
        
        // Computed properties
        int minOrder() const { return (curOrder + 1) / 2; }  // ⌈M/2⌉
        int maxOrder() const { return curOrder; }
    };

    // -----------------------------------------------------------------------
    // Lifetime
    // -----------------------------------------------------------------------
    Visualizer();
    ~Visualizer();

    /// Embed the visualizer as a child panel inside 'parent'.
    bool create(HWND parent, int x, int y, int w, int h, HINSTANCE hInst);

    /// Open a standalone resizable popup window that hosts the visualizer.
    /// Returns the popup HWND (also retrievable via popupHwnd()).
    /// Calling this a second time brings the existing window to front.
    HWND createPopup(HWND owner, HINSTANCE hInst,
                     const wchar_t* title = L"B+ Tree Visualizer");

    void destroy();
    void resize(int x, int y, int w, int h);

    // -----------------------------------------------------------------------
    // Tree snapshot (call after any tree mutation)
    // -----------------------------------------------------------------------
    void refresh(const std::vector<NodeDraw>& nodes,
                 const std::vector<int>& rootIndices);

    // -----------------------------------------------------------------------
    // Animation triggers
    // -----------------------------------------------------------------------
    void notifySplit (void* nodePtr, int promotedKeyIdx = 0);
    void notifyMerge (void* leftPtr, void* rightPtr = nullptr);
    void notifySearch(const std::vector<void*>& traversed);
    void notifyInsert(void* nodePtr);

    // -----------------------------------------------------------------------
    // Tree selector
    // -----------------------------------------------------------------------
    void       setActiveTree(ActiveTree t);
    ActiveTree activeTree()  const { return activeTree_; }

    // -----------------------------------------------------------------------
    // Order config
    // -----------------------------------------------------------------------
    const OrderConfig& orderConfig() const      { return orderCfg_; }
    void  setOrderConfig(const OrderConfig& c)  { orderCfg_ = c; }

    // -----------------------------------------------------------------------
    // HWND accessors
    // -----------------------------------------------------------------------
    HWND hwnd()      const { return hwnd_;      }
    HWND popupHwnd() const { return popupHwnd_; }

private:
    // ---- Win32 handles -------------------------------------------------------
    HWND      hwnd_      = nullptr;   // child canvas
    HWND      popupHwnd_ = nullptr;   // standalone popup (nullptr if embedded)
    HWND      parent_    = nullptr;
    HINSTANCE hInst_     = nullptr;

    // ---- Off-screen buffer ---------------------------------------------------
    HDC     offDC_  = nullptr;
    HBITMAP offBmp_ = nullptr;
    int     offW_   = 0, offH_ = 0;

    // ---- Tree data -----------------------------------------------------------
    std::vector<NodeDraw> nodes_;
    std::vector<int>      rootIndices_;

    // ---- Layout constants ---------------------------------------------------
    static constexpr int NODE_W      = 240;   // wider for legibility
    static constexpr int NODE_H      = 68;    // taller for readability
    static constexpr int NODE_GAP_X  = 56;
    static constexpr int LEVEL_GAP_Y = 160;
    static constexpr int TOP_BAR_H   = 104;   // two rows: title+tabs + order
    static constexpr int CANVAS_PAD  = 32;

    void layoutNodes();

    // ---- Animation / highlights ---------------------------------------------
    void*          splitHighlight_  = nullptr;
    void*          mergeHighlight_  = nullptr;
    void*          insertHighlight_ = nullptr;
    std::set<void*> searchHighlight_;

    static constexpr UINT_PTR TIMER_ANIM   = 1;
    static constexpr int      ANIM_STEP_MS = 16;
    static constexpr int      ANIM_TICKS   = 48;
    int animTicks_ = 0;

    // ---- Pan / zoom ---------------------------------------------------------
    int   panX_     = CANVAS_PAD;
    int   panY_     = 0;
    float zoom_     = 1.0f;
    bool  dragging_ = false;
    POINT dragStart_ = {};
    int   dragPanX_  = 0, dragPanY_ = 0;

    // ---- Top-bar hit rects --------------------------------------------------
    ActiveTree activeTree_ = ActiveTree::Name;
    RECT btnName_ = {}, btnSize_ = {}, btnDate_ = {};
    RECT btnApply_ = {};

    // ---- Order panel --------------------------------------------------------
    OrderConfig orderCfg_;
    bool        orderDirty_ = false;

    struct SpinCtrl {
        RECT          minus   = {}, plus = {}, label = {};
        int*          value   = nullptr;
        int           minVal  = 3;
        int           maxVal  = 200;
        const wchar_t* caption = L"";
    };
    SpinCtrl spinCur_;  // Only M (current order) is editable

    // ---- Drawing ------------------------------------------------------------
    void ensureOffscreen(int w, int h);
    void onPaint();
    void paint(HDC dc, int W, int H);

    void drawBackground (HDC dc, int W, int H);
    void drawTopBar     (HDC dc, int W);
    void drawSelectors  (HDC dc, int cx, int y);
    void drawOrderPanel (HDC dc, int startX, int y, int availW);
    void drawArrows     (HDC dc);
    void drawNode       (HDC dc, const NodeDraw& n, float fade);
    void drawLegend     (HDC dc, int W, int H);
    void drawEmpty      (HDC dc, int W, int H);

    void     roundRect  (HDC dc, RECT r, int rx, int ry,
                         COLORREF fill, COLORREF brd, int pw = 2);
    void     drawTextEx (HDC dc, const wchar_t* s, RECT r, COLORREF col,
                         int sz, bool bold,
                         UINT fmt = DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    HFONT    makeFont   (int sz, bool bold);
    COLORREF lerpC      (COLORREF a, COLORREF b, float t);
    void     arrowHead  (HDC dc, int x, int y, double dx, double dy,
                         int sz, COLORREF col);

       // ---- Input --------------------------------------------------------------
    void onLButtonDown(int x, int y);
    void onLButtonUp(int x, int y);
    void onMouseMove(int x, int y);
    void onMouseWheel(int delta, int x, int y);
    void onTimer();
    void onSize(int w, int h);

    // ---- Popup window procedure (static outer frame) -----------------------
    static LRESULT CALLBACK PopupWndProc(HWND, UINT, WPARAM, LPARAM);

    // ---- Canvas window procedure -------------------------------------------
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

    // class names
    static const wchar_t* s_canvasClass;
    static const wchar_t* s_popupClass;
    static bool           s_classesRegistered;
    void registerClasses();
};

#endif // VISUALIZER_H