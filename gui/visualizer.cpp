#include "visualizer.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <sstream>

// Colors
static constexpr COLORREF CLR_BACKGROUND  = RGB(30,  30,  42);
static constexpr COLORREF CLR_NODE_FILL   = RGB(48,  52,  70);
static constexpr COLORREF CLR_NODE_BORDER = RGB(100, 120, 180);
static constexpr COLORREF CLR_LEAF_FILL   = RGB(38,  55,  80);
static constexpr COLORREF CLR_LEAF_BORDER = RGB(80,  140, 220);
static constexpr COLORREF CLR_TEXT        = RGB(220, 230, 255);
static constexpr COLORREF CLR_SEARCH_FILL = RGB(30,  80,  160);
static constexpr COLORREF CLR_SEARCH_BRD  = RGB(60,  160, 255);
static constexpr COLORREF CLR_SPLIT_FILL  = RGB(160, 80,  0);
static constexpr COLORREF CLR_SPLIT_BRD   = RGB(255, 160, 0);
static constexpr COLORREF CLR_MERGE_FILL  = RGB(80,  0,   120);
static constexpr COLORREF CLR_MERGE_BRD   = RGB(180, 60,  220);
static constexpr COLORREF CLR_ARROW       = RGB(100, 180, 100);
static constexpr COLORREF CLR_BTN_ACTIVE  = RGB(60,  100, 200);
static constexpr COLORREF CLR_BTN_INACT   = RGB(50,  55,  75);
static constexpr COLORREF CLR_BTN_TEXT    = RGB(220, 230, 255);

// Registered window class name
static const wchar_t* VISUALIZER_CLASS = L"BPTreeVisualizer";

// ---------------------------------------------------------------------------
Visualizer::Visualizer() {}

Visualizer::~Visualizer() {
    destroy();
}

bool Visualizer::create(HWND parent, int x, int y, int width, int height, HINSTANCE hInst) {
    parent_ = parent;
    hInst_  = hInst;

    // Register class once
    WNDCLASSEXW wc = {};
    wc.cbSize       = sizeof(wc);
    wc.lpfnWndProc  = WndProc;
    wc.hInstance    = hInst;
    wc.hCursor      = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground= nullptr; // we handle WM_ERASEBKGND ourselves
    wc.lpszClassName= VISUALIZER_CLASS;
    RegisterClassExW(&wc); // Ignore failure (already registered on re-create)

    hwnd_ = CreateWindowExW(
        0, VISUALIZER_CLASS, nullptr,
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, width, height,
        parent, nullptr, hInst, this);

    if (!hwnd_) return false;

    SetTimer(hwnd_, TIMER_ANIM, ANIM_STEP_MS, nullptr);
    return true;
}

void Visualizer::destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, TIMER_ANIM);
        if (offDC_)  { DeleteDC(offDC_);     offDC_  = nullptr; }
        if (offBmp_) { DeleteObject(offBmp_); offBmp_ = nullptr; }
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void Visualizer::resize(int x, int y, int width, int height) {
    if (hwnd_) SetWindowPos(hwnd_, nullptr, x, y, width, height, SWP_NOZORDER);
}

// ---------------------------------------------------------------------------
// Notifications

void Visualizer::notifySplit(void* nodePtr, int /*promotedKeyIdx*/) {
    splitHighlight_ = nodePtr;
    mergeHighlight_ = nullptr;
    animTicks_      = animDuration_;
}

void Visualizer::notifyMerge(void* leftPtr, void* /*rightPtr*/) {
    mergeHighlight_ = leftPtr;
    splitHighlight_ = nullptr;
    animTicks_      = animDuration_;
}

void Visualizer::notifySearch(const std::vector<void*>& traversed) {
    searchHighlight_.clear();
    for (auto* p : traversed) searchHighlight_.insert(p);
    animTicks_ = animDuration_;
}

void Visualizer::setActiveTree(ActiveTree t) {
    if (activeTree_ != t) {
        activeTree_ = t;
        searchHighlight_.clear();
        splitHighlight_ = nullptr;
        mergeHighlight_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Layout & snapshot

void Visualizer::refresh(const std::vector<NodeDraw>& nodes,
                         const std::vector<int>& rootIndices)
{
    nodes_       = nodes;
    rootIndices_ = rootIndices;
    layoutNodes();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Visualizer::buildLevels() {
    levels_.clear();
    if (nodes_.empty()) return;

    // BFS from root indices
    std::map<int, int> levelMap; // nodeIdx → level
    std::vector<int> queue = rootIndices_;
    int lv = 0;
    while (!queue.empty()) {
        LayoutLevel ll;
        std::vector<int> next;
        for (int idx : queue) {
            if (idx < 0 || idx >= (int)nodes_.size()) continue;
            ll.nodeIndices.push_back(idx);
            levelMap[idx] = lv;
            // Children are stored by pointer; match to nodes_ list
            // (In our design, refresh() provides a flat list with childPtrs set)
        }
        levels_.push_back(ll);
        ++lv;
        // Build next level from children
        for (int idx : queue) {
            if (idx < 0 || idx >= (int)nodes_.size()) continue;
            for (auto* cp : nodes_[idx].childPtrs) {
                // Find child index in nodes_
                for (int ci = 0; ci < (int)nodes_.size(); ++ci) {
                    if (&nodes_[ci] == cp) { next.push_back(ci); break; }
                }
            }
        }
        queue = next;
    }
}

void Visualizer::layoutNodes() {
    if (nodes_.empty()) return;

    // Simple hierarchical layout: BFS assigns level + horizontal position
    // We store x/y in each node's rect.

    // First pass: assign levels
    std::vector<int> nodeLevels(nodes_.size(), -1);
    std::vector<int> queue = rootIndices_;
    int lv = 0;
    while (!queue.empty()) {
        std::vector<int> next;
        for (int idx : queue) {
            if (idx < 0 || idx >= (int)nodes_.size()) continue;
            if (nodeLevels[idx] != -1) continue;
            nodeLevels[idx] = lv;
            for (auto* cp : nodes_[idx].childPtrs) {
                for (int ci = 0; ci < (int)nodes_.size(); ++ci) {
                    if (&nodes_[ci] == cp) { next.push_back(ci); break; }
                }
            }
        }
        ++lv;
        queue = next;
    }

    int maxLevel = 0;
    for (int l : nodeLevels) if (l > maxLevel) maxLevel = l;

    // Group nodes by level
    std::vector<std::vector<int>> byLevel(maxLevel + 1);
    for (int i = 0; i < (int)nodes_.size(); ++i)
        if (nodeLevels[i] >= 0) byLevel[nodeLevels[i]].push_back(i);

    // Assign rects bottom-up, centering parents over children
    int startY = TOP_BAR_H + 20;
    for (int l = 0; l <= maxLevel; ++l) {
        auto& row = byLevel[l];
        int totalW = (int)row.size() * NODE_W + ((int)row.size() - 1) * NODE_GAP_X;
        int startX = 20;
        for (int j = 0; j < (int)row.size(); ++j) {
            int idx = row[j];
            int x   = startX + j * (NODE_W + NODE_GAP_X);
            int y   = startY + l * (NODE_H + LEVEL_GAP_Y);
            nodes_[idx].rect = { x, y, x + NODE_W, y + NODE_H };
            (void)totalW;
        }
    }
}

// ---------------------------------------------------------------------------
// Painting

void Visualizer::ensureOffscreen(int w, int h) {
    if (w == offW_ && h == offH_ && offDC_) return;
    if (offBmp_) DeleteObject(offBmp_);
    if (offDC_)  DeleteDC(offDC_);

    HDC hdc = GetDC(hwnd_);
    offDC_  = CreateCompatibleDC(hdc);
    offBmp_ = CreateCompatibleBitmap(hdc, w, h);
    SelectObject(offDC_, offBmp_);
    ReleaseDC(hwnd_, hdc);
    offW_ = w;
    offH_ = h;
}

void Visualizer::onPaint() {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd_, &ps);

    RECT rc;
    GetClientRect(hwnd_, &rc);
    int w = rc.right, h = rc.bottom;

    ensureOffscreen(w, h);
    paint(offDC_, w, h);
    BitBlt(hdc, 0, 0, w, h, offDC_, 0, 0, SRCCOPY);

    EndPaint(hwnd_, &ps);
}

void Visualizer::paint(HDC dc, int clientW, int clientH) {
    // Fill background
    HBRUSH bgBrush = CreateSolidBrush(CLR_BACKGROUND);
    RECT all = {0, 0, clientW, clientH};
    FillRect(dc, &all, bgBrush);
    DeleteObject(bgBrush);

    drawSelectors(dc, clientW);

    if (nodes_.empty()) {
        SetTextColor(dc, RGB(120,130,160));
        SetBkMode(dc, TRANSPARENT);
        RECT tr = {0, TOP_BAR_H, clientW, clientH};
        DrawTextW(dc, L"Index is empty — create files to build the tree.",
                  -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }

    // Apply pan/zoom transform via SetViewportOrgEx + SetMapMode
    // Simple approach: manually offset all coords by panX_/panY_ and scale
    int origX = panX_;
    int origY = panY_ + TOP_BAR_H;

    // Draw arrows first (behind nodes)
    SetViewportOrgEx(dc, origX, origY, nullptr);
    drawArrows(dc);

    // Draw nodes
    for (auto& n : nodes_) {
        RECT scaledRect = n.rect;
        drawNode(dc, n, scaledRect);
    }

    SetViewportOrgEx(dc, 0, 0, nullptr);
}

void Visualizer::drawSelectors(HDC dc, int clientW) {
    static const wchar_t* labels[] = { L"Name Tree", L"Size Tree", L"Date Tree" };
    int btnW = 100, btnH = 26, gap = 8;
    int totalW = 3 * btnW + 2 * gap;
    int startX = (clientW - totalW) / 2;
    int y = 5;

    for (int i = 0; i < 3; ++i) {
        RECT btn = { startX + i*(btnW+gap), y,
                     startX + i*(btnW+gap) + btnW, y + btnH };
        bool active = (static_cast<int>(activeTree_) == i);
        COLORREF fill   = active ? CLR_BTN_ACTIVE : CLR_BTN_INACT;
        COLORREF border = active ? RGB(120,160,255) : RGB(70,80,110);
        roundRect(dc, btn, 6, 6, fill, border);

        SetTextColor(dc, CLR_BTN_TEXT);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, labels[i], -1, &btn,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Store for hit-testing
        if (i == 0) btnName_ = btn;
        else if (i == 1) btnSize_ = btn;
        else             btnDate_ = btn;
    }
}

void Visualizer::drawArrows(HDC dc) {
    // Draw lines from parent nodes to child nodes, and leaf-to-leaf arrows
    HPEN arrowPen = CreatePen(PS_SOLID, 1, RGB(80, 100, 140));
    HPEN leafPen  = CreatePen(PS_SOLID, 2, CLR_ARROW);
    SelectObject(dc, arrowPen);

    for (auto& n : nodes_) {
        if (!n.isLeaf) {
            for (auto* cp : n.childPtrs) {
                if (!cp) continue;
                // Center bottom of parent → center top of child
                int px = n.rect.left + NODE_W/2;
                int py = n.rect.bottom;
                int cx = cp->rect.left + NODE_W/2;
                int cy = cp->rect.top;
                MoveToEx(dc, px, py, nullptr);
                LineTo(dc, cx, cy);
            }
        }
    }

    // Leaf linked-list arrows (rightward)
    SelectObject(dc, leafPen);
    for (auto& n : nodes_) {
        if (n.isLeaf && n.hasNext) {
            // Find next leaf (first node to the right on same level with isLeaf)
            // We draw a small curved arrow at the right edge of the leaf
            int px = n.rect.right;
            int py = n.rect.top + NODE_H/2;
            // Find target
            for (auto& m : nodes_) {
                if (&m == &n) continue;
                if (m.isLeaf && m.rect.top == n.rect.top && m.rect.left > n.rect.left) {
                    // Check adjacency (smallest left > n.right)
                    int cx = m.rect.left;
                    int cy = m.rect.top + NODE_H/2;
                    MoveToEx(dc, px, py, nullptr);
                    LineTo(dc, cx, cy);
                    // Arrow head
                    LineTo(dc, cx - 8, cy - 5);
                    MoveToEx(dc, cx, cy, nullptr);
                    LineTo(dc, cx - 8, cy + 5);
                    break;
                }
            }
        }
    }

    DeleteObject(arrowPen);
    DeleteObject(leafPen);
}

void Visualizer::drawNode(HDC dc, const NodeDraw& n, const RECT& r) {
    COLORREF fill, border;

    if (splitHighlight_ == n.nodePtr && animTicks_ > 0) {
        fill   = CLR_SPLIT_FILL;
        border = CLR_SPLIT_BRD;
    } else if (mergeHighlight_ == n.nodePtr && animTicks_ > 0) {
        fill   = CLR_MERGE_FILL;
        border = CLR_MERGE_BRD;
    } else if (searchHighlight_.count(n.nodePtr) && animTicks_ > 0) {
        fill   = CLR_SEARCH_FILL;
        border = CLR_SEARCH_BRD;
    } else if (n.isLeaf) {
        fill   = CLR_LEAF_FILL;
        border = CLR_LEAF_BORDER;
    } else {
        fill   = CLR_NODE_FILL;
        border = CLR_NODE_BORDER;
    }

    roundRect(dc, r, 8, 8, fill, border);

    // Draw keys as vertical slices
    if (n.numKeys > 0) {
        int sliceW = NODE_W / (n.numKeys + 1);
        // Draw dividers
        HPEN divPen = CreatePen(PS_SOLID, 1, border);
        SelectObject(dc, divPen);
        for (int i = 1; i <= n.numKeys; ++i) {
            int x = r.left + i * sliceW;
            MoveToEx(dc, x, r.top + 4, nullptr);
            LineTo(dc, x, r.bottom - 4);
        }
        DeleteObject(divPen);

        // Draw key text
        SetTextColor(dc, CLR_TEXT);
        SetBkMode(dc, TRANSPARENT);
        HFONT hFont = CreateFontW(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HFONT oldFont = (HFONT)SelectObject(dc, hFont);

        for (int i = 0; i < n.numKeys && i < (int)n.keyStrings.size(); ++i) {
            RECT kr = { r.left + i * sliceW, r.top,
                        r.left + (i+1) * sliceW, r.bottom };
            DrawTextW(dc, n.keyStrings[i].c_str(), -1, &kr,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        SelectObject(dc, oldFont);
        DeleteObject(hFont);
    } else {
        SetTextColor(dc, RGB(100,110,140));
        SetBkMode(dc, TRANSPARENT);
        RECT tr = r;
        DrawTextW(dc, L"(empty)", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Label: "L" for leaf, "I" for internal (small tag at top-right)
    {
        RECT tag = { r.right - 14, r.top + 2, r.right - 2, r.top + 14 };
        SetTextColor(dc, RGB(160,180,220));
        DrawTextW(dc, n.isLeaf ? L"L" : L"I", -1, &tag, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

void Visualizer::roundRect(HDC dc, const RECT& r, int rx, int ry,
                            COLORREF fill, COLORREF border)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN   pn = CreatePen(PS_SOLID, 2, border);
    HBRUSH oldBr = (HBRUSH)SelectObject(dc, br);
    HPEN   oldPn = (HPEN)SelectObject(dc, pn);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rx, ry);
    SelectObject(dc, oldBr);
    SelectObject(dc, oldPn);
    DeleteObject(br);
    DeleteObject(pn);
}

// ---------------------------------------------------------------------------
// Input handling

void Visualizer::onMouseWheel(int delta) {
    float factor = (delta > 0) ? 1.1f : 0.9f;
    zoom_ = std::clamp(zoom_ * factor, 0.2f, 4.0f);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Visualizer::onLButtonDown(int x, int y) {
    // Check selector buttons (in screen coords, not panned)
    auto inRect = [](const RECT& r, int px, int py) {
        return px >= r.left && px < r.right && py >= r.top && py < r.bottom;
    };
    if (inRect(btnName_, x, y)) {
        setActiveTree(ActiveTree::Name);
        // Notify main window (will call back with new snapshot)
        PostMessage(parent_, WM_USER + 200, 0, 0);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (inRect(btnSize_, x, y)) {
        setActiveTree(ActiveTree::Size);
        PostMessage(parent_, WM_USER + 200, 1, 0);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (inRect(btnDate_, x, y)) {
        setActiveTree(ActiveTree::Date);
        PostMessage(parent_, WM_USER + 200, 2, 0);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Begin pan
    dragging_  = true;
    dragStart_ = {x, y};
    dragPanX_  = panX_;
    dragPanY_  = panY_;
    SetCapture(hwnd_);
}

void Visualizer::onLButtonUp(int x, int y) {
    (void)x; (void)y;
    dragging_ = false;
    ReleaseCapture();
}

void Visualizer::onMouseMove(int x, int y) {
    if (dragging_) {
        panX_ = dragPanX_ + (x - dragStart_.x);
        panY_ = dragPanY_ + (y - dragStart_.y);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Visualizer::onTimer() {
    if (animTicks_ > 0) {
        --animTicks_;
        if (animTicks_ == 0) {
            searchHighlight_.clear();
            splitHighlight_ = nullptr;
            mergeHighlight_ = nullptr;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Visualizer::onSize(int w, int h) {
    (void)w; (void)h;
    if (offDC_)  { DeleteDC(offDC_);     offDC_  = nullptr; }
    if (offBmp_) { DeleteObject(offBmp_); offBmp_ = nullptr; }
    offW_ = offH_ = 0;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Window procedure

LRESULT CALLBACK Visualizer::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Visualizer* self = nullptr;
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<Visualizer*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<Visualizer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT:
        self->onPaint();
        return 0;

    case WM_ERASEBKGND:
        return 1; // Handled in WM_PAINT via double-buffer

    case WM_SIZE:
        self->onSize(LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_MOUSEWHEEL:
        self->onMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
        return 0;

    case WM_LBUTTONDOWN:
        self->onLButtonDown(LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_LBUTTONUP:
        self->onLButtonUp(LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_MOUSEMOVE:
        self->onMouseMove(LOWORD(lp), HIWORD(lp));
        return 0;

    case WM_TIMER:
        if (wp == TIMER_ANIM) self->onTimer();
        return 0;

    case WM_DESTROY:
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
