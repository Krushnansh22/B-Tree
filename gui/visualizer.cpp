// =============================================================================
// visualizer.cpp  –  B+ Tree Visualizer  (Win32)
// Key improvements over original:
//   1. createPopup() – proper standalone WS_OVERLAPPEDWINDOW with its own
//      WndProc (PopupWndProc) that hosts the canvas child.
//   2. Class registration centralised in registerClasses() – no double-register.
//   3. Crash fix: childPtrs rebuilt by index after nodes_ copy (no dangling ptrs)
//   4. Reingold-Tilford style layout (guaranteed no node overlap)
//   5. Leaf-chain arrows drawn with correct hasNext flag
//   6. AUTO-FIT: on every refresh the tree is scaled/centred to fill the panel
//   7. Larger NODE_W/NODE_H for legibility
//   8. Popup window: canvas resizes with the popup via WM_SIZE → resize()
// =============================================================================

#include "window.h"
#include "win_messages.h"
#include <climits>
#include <cmath>
#include <map>
#include <sstream>
#include <algorithm>
#include <windowsx.h>

#include "visualizer.h"

template<typename T>
T clampValue(T v, T lo, T hi) {
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

// ---------------------------------------------------------------------------
// Colour palette (Professional Modern Theme)
// ---------------------------------------------------------------------------

static constexpr COLORREF BG          = RGB(245, 247, 252);   // Main background
static constexpr COLORREF BG_BAR      = RGB(255, 255, 255);   // Top bar
static constexpr COLORREF BG_BAR_LINE = RGB(220, 225, 235);   // Bar border
static constexpr COLORREF DOT_COL     = RGB(225, 230, 240);   // Grid dots

// Internal nodes
static constexpr COLORREF NODE_FILL   = RGB(235, 245, 255);   // Soft blue
static constexpr COLORREF NODE_BRD    = RGB(70, 130, 255);    // Premium blue

// Leaf nodes
static constexpr COLORREF LEAF_FILL   = RGB(235, 255, 245);   // Soft mint
static constexpr COLORREF LEAF_BRD    = RGB(0, 180, 120);     // Emerald green

// Text
static constexpr COLORREF TEXT_PRI    = RGB(35, 45, 65);      // Primary text
static constexpr COLORREF TEXT_DIM    = RGB(120, 130, 150);   // Secondary text
static constexpr COLORREF TEXT_ACCENT = RGB(0, 120, 255);     // Accent blue
static constexpr COLORREF DIVIDER_COL = RGB(210, 220, 235);   // Divider lines

// Search highlight
static constexpr COLORREF HL_SEARCH_F = RGB(220, 240, 255);
static constexpr COLORREF HL_SEARCH_B = RGB(0, 140, 255);

// Split highlight
static constexpr COLORREF HL_SPLIT_F  = RGB(255, 245, 220);
static constexpr COLORREF HL_SPLIT_B  = RGB(255, 170, 0);

// Merge highlight
static constexpr COLORREF HL_MERGE_F  = RGB(245, 230, 255);
static constexpr COLORREF HL_MERGE_B  = RGB(170, 80, 255);

// Insert highlight
static constexpr COLORREF HL_INSERT_F = RGB(220, 255, 235);
static constexpr COLORREF HL_INSERT_B = RGB(0, 200, 100);

// Arrows
static constexpr COLORREF ARR_CHILD   = RGB(100, 140, 220);
static constexpr COLORREF ARR_LEAF    = RGB(0, 180, 120);

// Buttons
static constexpr COLORREF BTN_ACT     = RGB(0, 120, 255);
static constexpr COLORREF BTN_INACT   = RGB(245, 248, 252);
static constexpr COLORREF BTN_BRD_ACT = RGB(0, 100, 220);
static constexpr COLORREF BTN_BRD_IN  = RGB(210, 220, 235);

// Spinner controls
static constexpr COLORREF SPIN_FILL   = RGB(255, 255, 255);
static constexpr COLORREF SPIN_BRD    = RGB(210, 220, 235);
static constexpr COLORREF SPIN_BTN    = RGB(240, 245, 250);

// Apply button
static constexpr COLORREF APPLY_CLEAN = RGB(0, 180, 100);
static constexpr COLORREF APPLY_DIRTY = RGB(255, 160, 0);
static constexpr COLORREF APPLY_BRD_C = RGB(0, 150, 90);
static constexpr COLORREF APPLY_BRD_D = RGB(220, 140, 0);

// ---------------------------------------------------------------------------
// Static members
// ---------------------------------------------------------------------------
const wchar_t* Visualizer::s_canvasClass = L"BPTreeViz_Canvas";
const wchar_t* Visualizer::s_popupClass  = L"BPTreeViz_Popup";
bool           Visualizer::s_classesRegistered = false;

// ---------------------------------------------------------------------------
static inline bool hitTest(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

// ---------------------------------------------------------------------------
// registerClasses  – called once from create() and createPopup()
// ---------------------------------------------------------------------------
void Visualizer::registerClasses() {
    if (s_classesRegistered) return;
    s_classesRegistered = true;

    // Canvas (child) class
    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst_;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = s_canvasClass;
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    RegisterClassExW(&wc);

    // Popup (outer frame) class
    WNDCLASSEXW wp = {};
    wp.cbSize        = sizeof(wp);
    wp.lpfnWndProc   = PopupWndProc;
    wp.hInstance     = hInst_;
    wp.hIcon         = LoadIcon(nullptr, IDI_APPLICATION);
    wp.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wp.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wp.lpszClassName = s_popupClass;
    wp.style         = CS_HREDRAW | CS_VREDRAW;
    RegisterClassExW(&wp);
}

// ---------------------------------------------------------------------------
// Lifetime
// ---------------------------------------------------------------------------
Visualizer::Visualizer() = default;

Visualizer::~Visualizer() {
    destroy();
}

bool Visualizer::create(HWND parent, int x, int y, int w, int h,
                        HINSTANCE hInst)
{
    parent_ = parent;
    hInst_  = hInst;

    registerClasses();

    hwnd_ = CreateWindowExW(
        0,
        s_canvasClass,
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        x, y, w, h,
        parent,
        nullptr,
        hInst,
        this
    );

    if (!hwnd_)
        return false;

    // animation timer
    SetTimer(hwnd_, TIMER_ANIM, ANIM_STEP_MS, nullptr);

    // default B+ tree order config
    orderCfg_ = { 4 };

    // spin control init - only M (current order) is editable
    spinCur_ = { {}, {}, {}, &orderCfg_.curOrder, 3, 200, L"M" };

    return true;
}

// ---------------------------------------------------------------------------
// createPopup  – standalone tree viewer window
// ---------------------------------------------------------------------------
HWND Visualizer::createPopup(HWND owner, HINSTANCE hInst, const wchar_t* title)
{
    // If already open, just bring to front
    if (popupHwnd_) {
        ShowWindow(popupHwnd_, SW_RESTORE);
        SetForegroundWindow(popupHwnd_);
        return popupHwnd_;
    }

    hInst_ = hInst;
    registerClasses();

    // Create the outer popup window.  We store 'this' in GWLP_USERDATA of
    // the POPUP so PopupWndProc can resize the canvas on WM_SIZE.
    popupHwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        s_popupClass,
        title,
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        1500, 900,
        owner,               // owner (not parent, so it has its own taskbar entry)
        nullptr,
        hInst,
        this);               // lpCreateParams → PopupWndProc sets GWLP_USERDATA

    if (!popupHwnd_) return nullptr;

    // Create the canvas as a child of the popup
    parent_ = popupHwnd_;

    RECT rc;
    GetClientRect(popupHwnd_, &rc);

    hwnd_ = CreateWindowExW(0, s_canvasClass, nullptr,
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, rc.right, rc.bottom,
        popupHwnd_, nullptr, hInst, this);

    if (!hwnd_) { DestroyWindow(popupHwnd_); popupHwnd_ = nullptr; return nullptr; }

    SetTimer(hwnd_, TIMER_ANIM, ANIM_STEP_MS, nullptr);

    // Initialise spinner if not already done - only M (current order) is editable
    if (!spinCur_.value) {
        orderCfg_ = { 4 };
        spinCur_.value = &orderCfg_.curOrder; spinCur_.minVal = 3;  spinCur_.maxVal = 200; spinCur_.caption = L"M";
    }

    return popupHwnd_;
}

void Visualizer::destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, TIMER_ANIM);
        if (offDC_)  { DeleteDC(offDC_);      offDC_  = nullptr; }
        if (offBmp_) { DeleteObject(offBmp_); offBmp_ = nullptr; }
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    // Popup is destroyed via its own WM_DESTROY
    popupHwnd_ = nullptr;
}

void Visualizer::resize(int x, int y, int w, int h) {
    if (hwnd_) SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER);
}

// ---------------------------------------------------------------------------
// Notifications
// ---------------------------------------------------------------------------
void Visualizer::notifySplit(void* p, int) {
    splitHighlight_ = p; mergeHighlight_ = nullptr; insertHighlight_ = nullptr;
    animTicks_ = ANIM_TICKS;
}
void Visualizer::notifyMerge(void* p, void*) {
    mergeHighlight_ = p; splitHighlight_ = nullptr; insertHighlight_ = nullptr;
    animTicks_ = ANIM_TICKS;
}
void Visualizer::notifySearch(const std::vector<void*>& v) {
    searchHighlight_.clear();
    for (auto* p : v) searchHighlight_.insert(p);
    animTicks_ = ANIM_TICKS;
}
void Visualizer::notifyInsert(void* p) {
    insertHighlight_ = p;
    animTicks_ = ANIM_TICKS;
}

void Visualizer::setActiveTree(ActiveTree t) {
    if (activeTree_ == t) return;
    activeTree_ = t;
    searchHighlight_.clear();
    splitHighlight_ = mergeHighlight_ = insertHighlight_ = nullptr;
}

// ---------------------------------------------------------------------------
// Snapshot + layout
// ---------------------------------------------------------------------------
void Visualizer::refresh(const std::vector<NodeDraw>& nodes,
                         const std::vector<int>& rootIndices)
{
    // CRASH FIX: caller's childPtrs point into caller's vector.
    // We re-link by index after copying into nodes_.
    int N = (int)nodes.size();

    std::map<const NodeDraw*, int> ptrToIdx;
    for (int i = 0; i < N; ++i) ptrToIdx[&nodes[i]] = i;

    std::vector<std::vector<int>> childIdx(N);
    for (int i = 0; i < N; ++i)
        for (auto* cp : nodes[i].childPtrs) {
            auto it = ptrToIdx.find(cp);
            if (it != ptrToIdx.end()) childIdx[i].push_back(it->second);
        }

    nodes_ = nodes;
    for (auto& nd : nodes_) nd.childPtrs.clear();
    for (int i = 0; i < N; ++i)
        for (int ci : childIdx[i])
            nodes_[i].childPtrs.push_back(&nodes_[ci]);

    rootIndices_ = rootIndices;
    layoutNodes();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Layout  –  proper subtree-width algorithm (no overlaps)
// ---------------------------------------------------------------------------
void Visualizer::layoutNodes() {
    if (nodes_.empty()) return;

    int N = (int)nodes_.size();
    std::vector<int> subtreeW(N, 0);
    std::vector<int> order;
    std::vector<bool> visited(N, false);

    // Post-order DFS
    std::function<void(int)> dfs = [&](int i) {
        if (i < 0 || i >= N || visited[i]) return;

        visited[i] = true;

        for (auto* cp : nodes_[i].childPtrs) {
            int ci = (int)(cp - nodes_.data());
            dfs(ci);
        }

        order.push_back(i);
    };

    for (int r : rootIndices_) {
        dfs(r);
    }

    // Calculate subtree widths
    for (int i : order) {
        if (nodes_[i].childPtrs.empty()) {
            subtreeW[i] = NODE_W;
        } 
        else {
            int total = 0;

            for (auto* cp : nodes_[i].childPtrs) {
                int ci = (int)(cp - nodes_.data());
                total += subtreeW[ci];
            }

            total += NODE_GAP_X * ((int)nodes_[i].childPtrs.size() - 1);

            subtreeW[i] = std::max(total, NODE_W);
        }
    }

    // Place nodes
    std::function<void(int, int, int)> place =
        [&](int i, int leftX, int depth) {

        int y = CANVAS_PAD + depth * (NODE_H + LEVEL_GAP_Y);

        if (nodes_[i].childPtrs.empty()) {
            nodes_[i].rect = {
                leftX, y,
                leftX + NODE_W,
                y + NODE_H
            };
        } 
        else {
            int childX = leftX;

            for (auto* cp : nodes_[i].childPtrs) {
                int ci = (int)(cp - nodes_.data());

                place(ci, childX, depth + 1);

                childX += subtreeW[ci] + NODE_GAP_X;
            }

            int firstCi = (int)(nodes_[i].childPtrs.front() - nodes_.data());
            int lastCi  = (int)(nodes_[i].childPtrs.back() - nodes_.data());

            int midX =
                (nodes_[firstCi].rect.left +
                 nodes_[lastCi].rect.right) / 2 - NODE_W / 2;

            nodes_[i].rect = {
                midX, y,
                midX + NODE_W,
                y + NODE_H
            };
        }
    };

    int startX = CANVAS_PAD;

    for (int r : rootIndices_) {
        place(r, startX, 0);
        startX += subtreeW[r] + NODE_GAP_X * 2;
    }

    // Calculate tree size
    int treeW = startX;
    int treeH = 0;

    for (const auto& node : nodes_) {
        treeH = std::max(treeH, (int)node.rect.bottom);
    }

    // Canvas size
    RECT rc;
    GetClientRect(hwnd_, &rc);

    int canvasW = rc.right - rc.left;
    int canvasH = rc.bottom - rc.top;

    // Auto-fit zoom
    float zx = (float)canvasW / (float)treeW;
    float zy = (float)canvasH / (float)treeH;

    zoom_ = clampValue(std::min(zx, zy), 0.15f, 2.5f);

    panX_ = CANVAS_PAD;
    panY_ = CANVAS_PAD;
}

// ---------------------------------------------------------------------------
// Offscreen buffer
// ---------------------------------------------------------------------------
void Visualizer::ensureOffscreen(int w, int h) {
    if (w == offW_ && h == offH_ && offDC_) return;
    if (offBmp_) DeleteObject(offBmp_);
    if (offDC_)  DeleteDC(offDC_);
    HDC hdc = GetDC(hwnd_);
    offDC_  = CreateCompatibleDC(hdc);
    offBmp_ = CreateCompatibleBitmap(hdc, w, h);
    SelectObject(offDC_, offBmp_);
    ReleaseDC(hwnd_, hdc);
    offW_ = w; offH_ = h;
}

// ---------------------------------------------------------------------------
// Paint
// ---------------------------------------------------------------------------
void Visualizer::onPaint() {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd_, &ps);
    RECT rc; GetClientRect(hwnd_, &rc);
    ensureOffscreen(rc.right, rc.bottom);
    paint(offDC_, rc.right, rc.bottom);
    BitBlt(hdc, 0, 0, rc.right, rc.bottom, offDC_, 0, 0, SRCCOPY);
    EndPaint(hwnd_, &ps);
}

void Visualizer::paint(HDC dc, int W, int H) {
    drawBackground(dc, W, H);
    drawTopBar(dc, W);

    if (nodes_.empty()) {
        drawEmpty(dc, W, H);
    } else {
        // AUTO-FIT on every fresh layout (zoom_ reset to 1.0 by layoutNodes)
        if (zoom_ == 1.0f) {
            int minX = INT_MAX, maxX = INT_MIN, maxY = INT_MIN;
            for (auto& n : nodes_) {
                minX = std::min(minX, (int)n.rect.left);
                maxX = std::max(maxX, (int)n.rect.right);
                maxY = std::max(maxY, (int)n.rect.bottom);
            }
            int treeW  = (maxX - minX) + CANVAS_PAD * 2;
            int treeH  = maxY          + CANVAS_PAD * 2;
            int availW = W;
            int availH = H - TOP_BAR_H;
            if (treeW > 0 && treeH > 0 && availW > 0 && availH > 0) {
                float zx = (float)availW / (float)treeW;
                float zy = (float)availH / (float)treeH;
                zoom_ = std::clamp(std::min(zx, zy), 0.15f, 2.5f);
            }
            // Centre horizontally
            panX_ = (W - (int)((maxX - minX) * zoom_)) / 2 - (int)(minX * zoom_);
            panY_ = CANVAS_PAD;
        }

        XFORM xf = {};
        xf.eM11 = zoom_; xf.eM22 = zoom_;
        xf.eDx  = (float)panX_;
        xf.eDy  = (float)(panY_ + TOP_BAR_H);
        int oldMode = SetGraphicsMode(dc, GM_ADVANCED);
        SetWorldTransform(dc, &xf);

        drawArrows(dc);
        float fade = (animTicks_ > 0) ? (float)animTicks_ / ANIM_TICKS : 0.f;
        for (auto& n : nodes_) drawNode(dc, n, fade);

        XFORM identity = { 1, 0, 0, 1, 0, 0 };
        SetWorldTransform(dc, &identity);
        SetGraphicsMode(dc, oldMode);
    }

    drawLegend(dc, W, H);
}

// ---------------------------------------------------------------------------
// Background with dot grid
// ---------------------------------------------------------------------------
void Visualizer::drawBackground(HDC dc, int W, int H) {
    HBRUSH bg = CreateSolidBrush(BG);
    RECT   all = { 0, 0, W, H };
    FillRect(dc, &all, bg);
    DeleteObject(bg);

    const int GRID = 28;
    for (int y = TOP_BAR_H + GRID; y < H; y += GRID)
        for (int x = GRID; x < W; x += GRID)
            SetPixel(dc, x, y, DOT_COL);
}

// ---------------------------------------------------------------------------
// Top bar  (two rows)
// ---------------------------------------------------------------------------
void Visualizer::drawTopBar(HDC dc, int W) {
    HBRUSH br  = CreateSolidBrush(BG_BAR);
    RECT   bar = { 0, 0, W, TOP_BAR_H };
    FillRect(dc, &bar, br);
    DeleteObject(br);

    HPEN lp = CreatePen(PS_SOLID, 1, BG_BAR_LINE);
    SelectObject(dc, lp);
    MoveToEx(dc, 0, TOP_BAR_H - 1, nullptr);
    LineTo  (dc, W, TOP_BAR_H - 1);
    // Separator between row 1 and row 2
    MoveToEx(dc, 0, 46, nullptr);
    LineTo  (dc, W, 46);
    DeleteObject(lp);

    // Row 1: title  +  tree-tab buttons
    const int ROW1_Y = 6, ROW1_H = 34;
    drawTextEx(dc, L"B\u207A Tree Visualizer",
               { 12, ROW1_Y, 220, ROW1_Y + ROW1_H },
               TEXT_ACCENT, 13, true, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    drawSelectors(dc, W / 2, ROW1_Y + (ROW1_H - 28) / 2);

    // Hint text (right-aligned)
    drawTextEx(dc, L"Drag to pan  \u2022  Scroll to zoom",
               { W - 240, ROW1_Y, W - 8, ROW1_Y + ROW1_H },
               TEXT_DIM, 10, false, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // Row 2: order panel
    const int ROW2_Y = 52;
    drawOrderPanel(dc, 10, ROW2_Y, W - 20);
}

// ---------------------------------------------------------------------------
void Visualizer::drawSelectors(HDC dc, int cx, int y) {
    static const wchar_t* LABELS[] = { L"Name Tree", L"Size Tree", L"Date Tree" };
    const int BW = 100, BH = 28, GAP = 6;
    int startX = cx - (3 * BW + 2 * GAP) / 2;

    HFONT hf = makeFont(12, true);
    HFONT of = (HFONT)SelectObject(dc, hf);
    SetBkMode(dc, TRANSPARENT);

    RECT* rects[3] = { &btnName_, &btnSize_, &btnDate_ };
    for (int i = 0; i < 3; ++i) {
        RECT r = { startX + i*(BW+GAP), y,
                   startX + i*(BW+GAP) + BW, y + BH };
        *rects[i] = r;
        bool active = (static_cast<int>(activeTree_) == i);
        roundRect(dc, r, 8, 8,
                  active ? BTN_ACT : BTN_INACT,
                  active ? BTN_BRD_ACT : BTN_BRD_IN, 2);
        SetTextColor(dc, active ? RGB(235, 245, 255) : TEXT_DIM);
        DrawTextW(dc, LABELS[i], -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, of); DeleteObject(hf);
}

// ---------------------------------------------------------------------------
// Order panel  (row 2 of top bar)
// ---------------------------------------------------------------------------
void Visualizer::drawOrderPanel(HDC dc, int startX, int y, int availW) {
    const int LBL_W = 40, BTN_W = 22, VAL_W = 34, GAP = 8, H = 26;
    const int LABEL_W = 120;
    const int APPLY_W = 72;

    int x = startX;

    // Place M (current order) spinner
    spinCur_.label = { x, y, x + LBL_W, y + H };
    x += LBL_W + 2;
    spinCur_.minus = { x, y, x + BTN_W, y + H };
    x += BTN_W;
    spinCur_.plus  = { x + VAL_W, y, x + VAL_W + BTN_W, y + H };
    x += VAL_W + BTN_W + GAP;

    // Compute derived values
    int computedMin = orderCfg_.minOrder();
    int computedMax = orderCfg_.maxOrder();

    // Display read-only labels for min and max
    RECT minRect = { x, y, x + LABEL_W, y + H };
    RECT maxRect = { x + LABEL_W + GAP, y, x + LABEL_W + GAP + LABEL_W, y + H };
    x += LABEL_W + GAP + LABEL_W + GAP;

    // Apply button
    btnApply_ = { x, y, x + APPLY_W, y + H };

    HFONT hfB = makeFont(11, true);
    HFONT hfN = makeFont(11, false);
    SetBkMode(dc, TRANSPARENT);

    // Draw M spinner
    HFONT of = (HFONT)SelectObject(dc, hfB);
    SetTextColor(dc, TEXT_DIM);
    DrawTextW(dc, spinCur_.caption, -1, &spinCur_.label, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    roundRect(dc, spinCur_.minus, 4, 4, SPIN_BTN, SPIN_BRD, 1);
    SetTextColor(dc, TEXT_PRI);
    DrawTextW(dc, L"\u2212", -1, &spinCur_.minus, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT vr = { spinCur_.minus.right, y, spinCur_.plus.left, y + H };
    roundRect(dc, vr, 3, 3, SPIN_FILL, SPIN_BRD, 1);
    wchar_t buf[8]; _itow_s(*spinCur_.value, buf, 8, 10);
    SetTextColor(dc, TEXT_ACCENT);
    DrawTextW(dc, buf, -1, &vr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    roundRect(dc, spinCur_.plus, 4, 4, SPIN_BTN, SPIN_BRD, 1);
    SetTextColor(dc, TEXT_PRI);
    DrawTextW(dc, L"+", -1, &spinCur_.plus, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Draw read-only labels for min and max
    SelectObject(dc, hfN);
    SetTextColor(dc, TEXT_DIM);
    wchar_t minBuf[32], maxBuf[32];
    _snwprintf_s(minBuf, _TRUNCATE, L"min = \u2308M/2\u2309 = %d", computedMin);
    _snwprintf_s(maxBuf, _TRUNCATE, L"max = M = %d", computedMax);
    
    DrawTextW(dc, minBuf, -1, &minRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawTextW(dc, maxBuf, -1, &maxRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Draw Apply button (orange when dirty, green when clean)
    {
        COLORREF apFill = orderDirty_ ? APPLY_DIRTY : APPLY_CLEAN;
        COLORREF apBrd  = orderDirty_ ? APPLY_BRD_D : APPLY_BRD_C;
        roundRect(dc, btnApply_, 6, 6, apFill, apBrd, 2);
        SelectObject(dc, hfB);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, L"Apply", -1, &btnApply_, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    SelectObject(dc, of);
    DeleteObject(hfB);
    DeleteObject(hfN);
}

// ---------------------------------------------------------------------------
// Arrows
// ---------------------------------------------------------------------------
void Visualizer::drawArrows(HDC dc) {
    // Parent → child  (straight lines with arrowheads)
    HPEN cp = CreatePen(PS_SOLID, 2, ARR_CHILD);
    SelectObject(dc, cp);
    for (auto& n : nodes_) {
        if (n.isLeaf) continue;
        for (auto* ch : n.childPtrs) {
            if (!ch) continue;
            int px = n.rect.left  + NODE_W / 2;
            int py = n.rect.bottom;
            int cx = ch->rect.left + NODE_W / 2;
            int cy = ch->rect.top;
            MoveToEx(dc, px, py, nullptr);
            LineTo  (dc, cx, cy);
            arrowHead(dc, cx, cy, (double)(cx - px), (double)(cy - py), 9, ARR_CHILD);
        }
    }
    DeleteObject(cp);

    // Leaf chain  (dashed green horizontal arrows)
    std::vector<int> leafIdx;
    for (int i = 0; i < (int)nodes_.size(); ++i)
        if (nodes_[i].isLeaf) leafIdx.push_back(i);
    std::sort(leafIdx.begin(), leafIdx.end(), [&](int a, int b) {
        return nodes_[a].rect.left < nodes_[b].rect.left;
    });

    HPEN lp = CreatePen(PS_DOT, 1, ARR_LEAF);
    SelectObject(dc, lp);
    SetBkMode(dc, TRANSPARENT);
    for (int k = 0; k + 1 < (int)leafIdx.size(); ++k) {
        int i = leafIdx[k];
        if (!nodes_[i].hasNext) continue;
        int j = leafIdx[k + 1];
        int y1 = nodes_[i].rect.top + NODE_H / 2;
        int x1 = nodes_[i].rect.right;
        int y2 = nodes_[j].rect.top + NODE_H / 2;
        int x2 = nodes_[j].rect.left;
        MoveToEx(dc, x1 + 2, y1, nullptr);
        LineTo  (dc, x2 - 2, y2);
        arrowHead(dc, x2, y2, (double)(x2 - x1), 0.0, 8, ARR_LEAF);
    }
    DeleteObject(lp);
}

// ---------------------------------------------------------------------------
// Node
// ---------------------------------------------------------------------------
void Visualizer::drawNode(HDC dc, const NodeDraw& n, float fade) {
    const RECT& r     = n.rect;
    COLORREF baseFill = n.isLeaf ? LEAF_FILL : NODE_FILL;
    COLORREF baseBrd  = n.isLeaf ? LEAF_BRD  : NODE_BRD;
    COLORREF fill = baseFill, brd = baseBrd;

    if (fade > 0.f) {
        if      (splitHighlight_  == n.nodePtr)      { fill = lerpC(baseFill, HL_SPLIT_F,  fade); brd = lerpC(baseBrd, HL_SPLIT_B,  fade); }
        else if (mergeHighlight_  == n.nodePtr)      { fill = lerpC(baseFill, HL_MERGE_F,  fade); brd = lerpC(baseBrd, HL_MERGE_B,  fade); }
        else if (insertHighlight_ == n.nodePtr)      { fill = lerpC(baseFill, HL_INSERT_F, fade); brd = lerpC(baseBrd, HL_INSERT_B, fade); }
        else if (searchHighlight_.count(n.nodePtr))  { fill = lerpC(baseFill, HL_SEARCH_F, fade); brd = lerpC(baseBrd, HL_SEARCH_B, fade); }
    }

    // Glow ring (drawn first, behind the node body)
    bool isHL = (fade > 0.3f) &&
        (splitHighlight_ == n.nodePtr || mergeHighlight_ == n.nodePtr ||
         insertHighlight_ == n.nodePtr || searchHighlight_.count(n.nodePtr));
    if (isHL) {
        RECT gr = { r.left-4, r.top-4, r.right+4, r.bottom+4 };
        HPEN   gp = CreatePen(PS_SOLID, 3, lerpC(BG, brd, fade * 0.7f));
        HBRUSH nb = (HBRUSH)GetStockObject(NULL_BRUSH);
        HPEN   op = (HPEN)SelectObject(dc, gp);
        HBRUSH ob = (HBRUSH)SelectObject(dc, nb);
        RoundRect(dc, gr.left, gr.top, gr.right, gr.bottom, 14, 14);
        SelectObject(dc, op); SelectObject(dc, ob);
        DeleteObject(gp);
    }

    roundRect(dc, r, 10, 10, fill, brd, 2);

    // Key dividers + text
    HFONT hf = makeFont(11, false);
    HFONT of = (HFONT)SelectObject(dc, hf);
    SetBkMode(dc, TRANSPARENT);

    if (n.numKeys > 0) {
        int sliceW = NODE_W / n.numKeys;

        HPEN dp  = CreatePen(PS_SOLID, 1, DIVIDER_COL);
        HPEN op2 = (HPEN)SelectObject(dc, dp);
        for (int i = 1; i < n.numKeys; ++i) {
            int x = r.left + i * sliceW;
            MoveToEx(dc, x, r.top + 6,    nullptr);
            LineTo  (dc, x, r.bottom - 6);
        }
        SelectObject(dc, op2); DeleteObject(dp);

        SetTextColor(dc, TEXT_PRI);
        for (int i = 0; i < n.numKeys && i < (int)n.keyStrings.size(); ++i) {
            RECT kr = { r.left + i * sliceW,     r.top,
                        r.left + (i+1) * sliceW, r.bottom };
            DrawTextW(dc, n.keyStrings[i].c_str(), -1, &kr,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
    } else {
        SetTextColor(dc, TEXT_DIM);
        RECT tr = r;
        DrawTextW(dc, L"(empty)", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, of); DeleteObject(hf);

    // Type badge  "L" = leaf  "I" = internal
    {
        HFONT bf  = makeFont(9, true);
        HFONT ob2 = (HFONT)SelectObject(dc, bf);
        SetTextColor(dc, n.isLeaf ? lerpC(LEAF_BRD, HL_INSERT_B, 0.5f) : TEXT_DIM);
        RECT tag = { r.right - 17, r.top + 3, r.right - 3, r.top + 15 };
        DrawTextW(dc, n.isLeaf ? L"L" : L"I", -1, &tag,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, ob2); DeleteObject(bf);
    }
}

// ---------------------------------------------------------------------------
// Empty state
// ---------------------------------------------------------------------------
void Visualizer::drawEmpty(HDC dc, int W, int H) {
    int cx = W / 2, cy = (TOP_BAR_H + H) / 2;
    HPEN p  = CreatePen(PS_SOLID, 1, RGB(35, 42, 70));
    HPEN op = (HPEN)SelectObject(dc, p);
    MoveToEx(dc, cx,    cy-40, nullptr); LineTo(dc, cx,    cy+10);
    MoveToEx(dc, cx,    cy-20, nullptr); LineTo(dc, cx-50, cy+10);
    MoveToEx(dc, cx,    cy-20, nullptr); LineTo(dc, cx+50, cy+10);
    MoveToEx(dc, cx-50, cy+10, nullptr); LineTo(dc, cx-80, cy+40);
    MoveToEx(dc, cx-50, cy+10, nullptr); LineTo(dc, cx-20, cy+40);
    MoveToEx(dc, cx+50, cy+10, nullptr); LineTo(dc, cx+20, cy+40);
    MoveToEx(dc, cx+50, cy+10, nullptr); LineTo(dc, cx+80, cy+40);
    SelectObject(dc, op); DeleteObject(p);

    HFONT hf = makeFont(14, false);
    HFONT of = (HFONT)SelectObject(dc, hf);
    SetTextColor(dc, TEXT_DIM);
    SetBkMode(dc, TRANSPARENT);
    RECT tr = { 0, cy + 55, W, cy + 80 };
    DrawTextW(dc, L"Tree is empty \u2014 index a directory to begin", -1, &tr,
              DT_CENTER | DT_SINGLELINE);
    SelectObject(dc, of); DeleteObject(hf);
}

// ---------------------------------------------------------------------------
// Legend
// ---------------------------------------------------------------------------
void Visualizer::drawLegend(HDC dc, int /*W*/, int H) {
    struct E { COLORREF f, b; const wchar_t* lbl; };
    static const E entries[] = {
        { NODE_FILL,   NODE_BRD,    L"Internal" },
        { LEAF_FILL,   LEAF_BRD,    L"Leaf"     },
        { HL_SEARCH_F, HL_SEARCH_B, L"Search"   },
        { HL_INSERT_F, HL_INSERT_B, L"Insert"   },
        { HL_SPLIT_F,  HL_SPLIT_B,  L"Split"    },
        { HL_MERGE_F,  HL_MERGE_B,  L"Merge"    },
    };
    const int COUNT = (int)(sizeof(entries) / sizeof(entries[0]));

    HFONT hf = makeFont(10, false);
    HFONT of = (HFONT)SelectObject(dc, hf);
    SetBkMode(dc, TRANSPARENT);

    int bx = 8, by = H - 4 - COUNT * 17;
    for (int i = 0; i < COUNT; ++i) {
        RECT sw = { bx, by+2, bx+13, by+13 };
        roundRect(dc, sw, 3, 3, entries[i].f, entries[i].b, 1);
        SetTextColor(dc, TEXT_DIM);
        RECT tr = { bx+18, by, bx+110, by+16 };
        DrawTextW(dc, entries[i].lbl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        by += 17;
    }
    SelectObject(dc, of); DeleteObject(hf);
}

// ---------------------------------------------------------------------------
// Drawing helpers
// ---------------------------------------------------------------------------
void Visualizer::roundRect(HDC dc, RECT r, int rx, int ry,
                            COLORREF fill, COLORREF brd, int pw)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN   pn = CreatePen(PS_SOLID, pw, brd);
    HBRUSH ob = (HBRUSH)SelectObject(dc, br);
    HPEN   op = (HPEN)  SelectObject(dc, pn);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rx, ry);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pn);
}

void Visualizer::drawTextEx(HDC dc, const wchar_t* s, RECT r,
                             COLORREF col, int sz, bool bold, UINT fmt)
{
    HFONT hf = makeFont(sz, bold);
    HFONT of = (HFONT)SelectObject(dc, hf);
    SetTextColor(dc, col);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s, -1, &r, fmt);
    SelectObject(dc, of); DeleteObject(hf);
}

HFONT Visualizer::makeFont(int sz, bool bold) {
    return CreateFontW(sz, 0, 0, 0,
                       bold ? FW_BOLD : FW_NORMAL,
                       FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_SWISS, L"Segoe UI Variable");
}

COLORREF Visualizer::lerpC(COLORREF a, COLORREF b, float t) {
    t = clampValue(t, 0.f, 1.f);

    return RGB(
        (int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t),
        (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t),
        (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t)
    );
}

void Visualizer::arrowHead(HDC dc, int x, int y,
                            double dx, double dy, int sz, COLORREF col)
{
    double len = sqrt(dx*dx + dy*dy);
    if (len < 1.0) return;
    double ux = dx/len, uy = dy/len;
    double lx = -uy*sz*0.5, ly = ux*sz*0.5;
    POINT head[3] = {
        { x, y },
        { (int)(x - ux*sz + lx), (int)(y - uy*sz + ly) },
        { (int)(x - ux*sz - lx), (int)(y - uy*sz - ly) }
    };
    HBRUSH br = CreateSolidBrush(col);
    HPEN   pn = CreatePen(PS_SOLID, 1, col);
    HBRUSH ob = (HBRUSH)SelectObject(dc, br);
    HPEN   op = (HPEN)  SelectObject(dc, pn);
    Polygon(dc, head, 3);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pn);
}


void Visualizer::onLButtonDown(int x, int y) {
    // Tree-tab buttons
    if (hitTest(btnName_, x, y)) {
        setActiveTree(ActiveTree::Name);
        if (parent_) PostMessageW(parent_, WM_TREE_SELECTOR, 0, 0);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (hitTest(btnSize_, x, y)) {
        setActiveTree(ActiveTree::Size);
        if (parent_) PostMessageW(parent_, WM_TREE_SELECTOR, 1, 0);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (hitTest(btnDate_, x, y)) {
        setActiveTree(ActiveTree::Date);
        if (parent_) PostMessageW(parent_, WM_TREE_SELECTOR, 2, 0);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Spin controls
    auto handleSpin = [&](SpinCtrl& s) -> bool {
        if (hitTest(s.minus, x, y)) {
            if (*s.value > s.minVal) {
                --(*s.value);
                orderDirty_ = true;
            }
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }

        if (hitTest(s.plus, x, y)) {
            if (*s.value < s.maxVal) {
                ++(*s.value);
                orderDirty_ = true;
            }
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }
        return false;
    };

    if (handleSpin(spinCur_)) return;

    // Apply button
    if (hitTest(btnApply_, x, y)) {
        if (orderDirty_) {
            orderDirty_ = false;
            HWND notify = popupHwnd_ ? GetWindow(popupHwnd_, GW_OWNER) : parent_;
            if (notify) {
                PostMessageW(notify, WM_ORDER_CHANGE, (WPARAM)orderCfg_.curOrder, 0);
            }
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }

    // Start panning (only in canvas area)
    if (y > TOP_BAR_H && hwnd_) {
        dragging_  = true;
        dragStart_ = { x, y };
        dragPanX_  = panX_;
        dragPanY_  = panY_;
        SetCapture(hwnd_);
    }
}

void Visualizer::onLButtonUp(int, int) {
    if (dragging_) {
        dragging_ = false;
        if (hwnd_) ReleaseCapture();
    }
}

void Visualizer::onMouseMove(int x, int y) {
    if (dragging_) {
        panX_ = dragPanX_ + (x - dragStart_.x);
        panY_ = dragPanY_ + (y - dragStart_.y);

        if (hwnd_)
            InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Visualizer::onMouseWheel(int delta, int x, int y) {
    if (!hwnd_) return;

    POINT p = { x, y };
    ScreenToClient(hwnd_, &p);

    float oldZoom = zoom_;
    float factor = (delta > 0) ? 1.15f : (1.0f / 1.15f);

    zoom_ = clampValue(zoom_ * factor, 0.10f, 6.0f);

    float worldX = (p.x - panX_) / oldZoom;
    float worldY = (p.y - (panY_ + TOP_BAR_H)) / oldZoom;

    panX_ = p.x - static_cast<int>(worldX * zoom_);
    panY_ = p.y - TOP_BAR_H - static_cast<int>(worldY * zoom_);

    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Visualizer::onTimer() {
    if (animTicks_ <= 0) return;

    --animTicks_;

    if (animTicks_ == 0) {
        searchHighlight_.clear();
        splitHighlight_ = nullptr;
        mergeHighlight_ = nullptr;
        insertHighlight_ = nullptr;
    }

    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Visualizer::onSize(int, int) {
    if (offDC_) {
        DeleteDC(offDC_);
        offDC_ = nullptr;
    }

    if (offBmp_) {
        DeleteObject(offBmp_);
        offBmp_ = nullptr;
    }

    offW_ = offH_ = 0;

    zoom_ = 1.0f;
    panX_ = CANVAS_PAD;
    panY_ = CANVAS_PAD;

    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Popup window procedure  (outer frame)
// ---------------------------------------------------------------------------
LRESULT CALLBACK Visualizer::PopupWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Visualizer* self = nullptr;

    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<Visualizer*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Visualizer*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_SIZE: {
        // Resize the canvas child to fill the popup client area
        int W = LOWORD(lp), H = HIWORD(lp);
        if (self->hwnd_)
            SetWindowPos(self->hwnd_, nullptr, 0, 0, W, H,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_CLOSE:
        // Hide rather than destroy so state is preserved
        ShowWindow(hwnd, SW_HIDE);
        return 0;

    case WM_DESTROY:
        self->popupHwnd_ = nullptr;
        return 0;

    // Forward tree-selector and order-change messages to the AppWindow owner
    case WM_TREE_SELECTOR:
    case WM_ORDER_CHANGE: {
        HWND owner = GetWindow(hwnd, GW_OWNER);
        if (owner) PostMessageW(owner, msg, wp, lp);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------------------
// Canvas window procedure
// ---------------------------------------------------------------------------
LRESULT CALLBACK Visualizer::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Visualizer* self = nullptr;

    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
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
    return 1;

case WM_SIZE:
    self->onSize(LOWORD(lp), HIWORD(lp));
    return 0;

case WM_MOUSEWHEEL:
    self->onMouseWheel(
        GET_WHEEL_DELTA_WPARAM(wp),
        GET_X_LPARAM(lp),
        GET_Y_LPARAM(lp)
    );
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
    if (wp == TIMER_ANIM)
        self->onTimer();
    return 0;

case WM_DESTROY:
    return 0;
}

return DefWindowProcW(hwnd, msg, wp, lp);
}