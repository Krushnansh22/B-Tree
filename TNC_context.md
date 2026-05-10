# TNC Context Reference — Tree Node Cache for Flash File Systems

> Companion document to `TNC_implementation_prompt.md`
> Source: *"An Improved B+ Tree for Flash File Systems"* — Ferenc Havasi, University of Szeged (SOFSEM 2011)

---

## Table of Contents

1. [Flash Memory Fundamentals](#1-flash-memory-fundamentals)
2. [Why Standard File Systems Fail on Flash](#2-why-standard-file-systems-fail-on-flash)
3. [JFFS / JFFS2 — Prior Art and Limitations](#3-jffs--jffs2--prior-art-and-limitations)
4. [B+ Tree Recap](#4-b-tree-recap)
5. [Wandering Tree — The Intermediate Solution](#5-wandering-tree--the-intermediate-solution)
6. [TNC — Tree Node Cache](#6-tnc--tree-node-cache)
7. [Power Loss Safety](#7-power-loss-safety)
8. [Experimental Results](#8-experimental-results)
9. [Related Work Comparison](#9-related-work-comparison)
10. [Glossary](#10-glossary)

---

## 1. Flash Memory Fundamentals

Flash is **non-volatile** storage (retains data without power) that is **electrically erasable and reprogrammable**.

### Critical Constraint

Flash memory can be **read/written** at fine granularity (byte or page), but it must be **erased at block granularity** — and only then can be written again.

| Property | NOR Flash | NAND Flash |
|---|---|---|
| Read/write granularity | Byte-level | Page-level (512 or 2048 bytes) |
| Write speed | Slow | Fast |
| Read speed | Fast | Fast |
| Erase speed | Very slow | Fast |
| Execute-in-Place (XIP) | Yes | No |
| Fault tolerance | No | Yes |
| Price | Expensive | Cheap |
| Typical use | Firmware, boot ROMs | Mobile storage, SSDs |

**Block erase size:** typically 8 KB – 256 KB per block.

**Erase cycle limit:** ~100,000 erase cycles per block. After this, the block becomes unreliable.

### Why This Matters for Data Structures

To update even **a single pointer (a few bytes)** in a data structure stored on flash:
1. Read the entire block (~128 KB) into RAM
2. Modify the few bytes
3. Erase the entire block
4. Write the entire block back

This is massively wasteful for tree structures where pointer updates happen constantly.

---

## 2. Why Standard File Systems Fail on Flash

File systems like **FAT, ext2/3, NTFS** were designed for hard disks, which allow unlimited in-place overwrites. They all have **hotspot areas** — regions written to far more frequently than others (e.g., the FAT table, superblock, inode table). On flash, these hotspots would exhaust their erase cycle limit very quickly.

### FTL — Flash Translation Layer

A common workaround is the **Flash Translation Layer (FTL)**, used in USB drives and SD cards. FTL:
- Presents a virtual block address space to the OS
- Internally maps logical blocks to physical blocks
- Tracks erase counts per block
- Swaps high-use and low-use blocks to distribute wear

**Limitation:** FTL does not solve the core performance problem. Updating a few bytes of a search tree still requires erasing and rewriting an entire physical erase block (~128 KB).

For **root file systems** on embedded devices, it is better to use a flash-native file system that understands the underlying storage model.

---

## 3. JFFS / JFFS2 — Prior Art and Limitations

### JFFS (Journalling Flash File System)

Core idea: the file system is a **sequential journal**. Every modification is appended as a new journal entry (node). No in-place updates.

**Mount procedure:** Scan the entire journal and replay all events into RAM to build an index.

**Garbage collection:** When space runs low:
1. Copy all still-valid nodes from the beginning of the used area
2. Erase the now-empty area

**Problem:** If a dirty (deleted/overwritten) area is in the middle of the journal, freeing it requires copying half the entire journal.

### JFFS2 (Improved)

Fixes the mid-journal dirty problem by maintaining **per-erase-block dirty ratios** via linked lists. Selectively erases the dirtiest blocks first, occasionally erasing clean blocks for wear leveling.

**Still unresolved — Mount time problem:**

JFFS2 stores per-erase-block summary info at the end of each block (reducing but not eliminating scan time). However:

- **Mount time and memory usage are both O(flash size)**
- Over 512 MB becomes impractical, especially with large files (e.g., video)

**Root cause:** The index is rebuilt in RAM from scratch every mount. It is never persisted to flash.

**Solution required:** Store the index *on flash* so it doesn't need full reconstruction at mount time.

---

## 4. B+ Tree Recap

The B+ tree is the standard data structure for indexing in file systems and databases (PostgreSQL, MySQL, ReiserFS, XFS, NTFS, JFS2 all use it).

### Properties

- Stores records as `(key, data)` pairs; keys are unique.
- **Data lives only in leaf nodes.** Internal (index) nodes hold only keys and child pointers.
- An index node of order `d` holds:
  - Minimum: `d` keys, `d+1` pointers
  - Maximum: `2d` keys, `2d+1` pointers
- **Height:** At most `log_d(n) + 1` for `n` records.
- **Insert/delete cost:** O(log_d(n))
- **Fanout** = maximum children per node = `2d`

### Why B+ Trees Break on Flash

B+ trees are designed for **hard disks** where blocks can be overwritten freely. During an insertion:
1. Find the correct leaf — update it in place
2. If the leaf overflows, split and update the parent index node — in place

Each "in place" update on flash = erase entire block + rewrite. Completely impractical for write-heavy workloads.

---

## 5. Wandering Tree — The Intermediate Solution

Used in **LogFS** (a Linux flash file system, never completed — superseded by UBIFS).

### Core Idea

Instead of modifying an existing node in place, **write a new copy of the node** to a fresh flash location, then mark the old location as garbage (obsolete).

But updating a child node means the parent's pointer to it is now stale — so the parent must also be rewritten. This cascades all the way up to the root.

```
Before insert:          After insert of new node A':
      Root                       Root'
     /    \                     /    \
    E      F-G                E'      F-G
   / \                       / \
  A   B-C-D                A'  B-C-D
```

**Cost per insert:** `h` new nodes written, `h` old nodes become garbage, where `h = O(log_d(n))`.

**Still O(log n) flash writes per insert** — better than in-place (which required full block erase), but still too many for high-frequency insertions.

---

## 6. TNC — Tree Node Cache

TNC is the algorithm implemented in **UBIFS** (Unsorted Block Image File System), developed by the University of Szeged in cooperation with Nokia, and merged into the Linux kernel mainline.

### Architecture

```
┌─────────────────────────────────────┐
│              RAM (Memory)           │
│                                     │
│    [Root]──[Index]──[Index]         │
│       └──[Index (dirty)]            │
│                                     │
└─────────────────────────────────────┘
              │         ▲
        commit│         │load on demand
              ▼         │
┌─────────────────────────────────────┐
│              FLASH                  │
│                                     │
│  [Root']  [Idx] [Idx] [Idx]         │
│  [Leaf][Leaf][Leaf][Leaf][Leaf]     │
│                                     │
│  BUD area: [Leaf][Leaf][Leaf]...    │
│                                     │
└─────────────────────────────────────┘
```

When **unmounted**: entire tree on flash in standard B+ tree format.
When **mounted**: index nodes are loaded into RAM on demand and cached.

### In-Memory Node Structure

Each index node loaded into RAM contains:

```
struct tnc_node {
    bool         clean;           // false = modified (dirty), true = unmodified
    flash_addr_t flash_address;   // where this node lives on flash
    key_t        keys[];          // B+ tree keys
    child_ptr_t  children[];      // each child tagged: {IN_MEMORY | ON_FLASH, addr/ptr}
}
```

### Core Invariant

> **If an index node is in RAM, its children may be in RAM or on flash.**
> **If an index node is NOT in RAM, ALL its children are on flash.**

This invariant guarantees that you can always find flash addresses to reconstruct parent→child links during commit.

---

### Operation Details

#### Search (Read)

```
p = load_root_into_memory()
loop:
  if p is the target leaf → return p.data
  child_ref = find_child_for_key(p, key)
  if child_ref.location == IN_MEMORY:
    p = child_ref.ptr
  else:
    node = load_from_flash(child_ref.flash_address)
    mark child_ref in p as IN_MEMORY pointing to node
    p = node
```

**No flash writes on read.** Cache is populated lazily.

---

#### Insert (Write)

```
1. Write leaf data → flash BUD area immediately
   (BUD erase blocks are reserved exclusively for leaf nodes)
2. Load into memory: all index nodes requiring structural change (usually 1)
3. Apply B+ tree insert/split logic entirely in memory
4. Mark all changed index nodes as DIRTY
5. Return (no index flash write yet)
```

**Flash writes during insert:** 1 (the leaf only). Index changes are deferred.

---

#### Delete

```
1. Load into memory: all index nodes requiring structural change (usually 1)
2. Apply B+ tree delete/merge/rotate logic entirely in memory
3. Mark all changed index nodes as DIRTY
```

**Flash writes during delete:** 0 (only memory modifications).

---

#### Commit (Dirty-cache Flush to Flash)

Triggered on: buffer full, unmount, or explicit sync.

```
loop while any dirty node exists:
  n = find dirty node with NO dirty children   ← bottom-up order
  write new_node to flash (include children's current flash addresses)
  mark n.old_flash_address as GARBAGE on flash
  n.flash_address = new_node.flash_address
  if n is not root:
    mark n.parent as DIRTY
  mark n as CLEAN
```

**Why bottom-up?** A parent's flash copy must reference the children's *latest* flash addresses. If a child is dirty, it hasn't been written yet, so its flash address is stale. Commit children first, then parents.

---

#### Clean-cache Eviction (Memory Pressure)

Evict unmodified nodes to free RAM without needing a flash write:

```
loop until target_freed:
  n = find CLEAN node where ALL children are ON_FLASH
  parent_ptr_to_n.type = ON_FLASH
  parent_ptr_to_n.flash_address = n.flash_address
  free n from memory
```

These nodes can be safely evicted because:
- They haven't been modified (clean), so no new flash write is needed.
- All their children are on flash, so the invariant is maintained after removal.

---

### BUD Erase Blocks

UBIFS divides erase blocks into two categories:

| Type | Contents | Purpose |
|---|---|---|
| BUD erase blocks | Leaf nodes only | Written during insert; isolated for easy recovery |
| Non-BUD erase blocks | Index nodes + everything else | Written only during commit |

This separation means the journal only needs to track BUD blocks to reconstruct recent insertions after power loss.

---

## 7. Power Loss Safety

Power loss at any moment (common in embedded/mobile devices) must not corrupt the file system.

### Journal Entries (stored on flash as they happen)

| Event | Journal entry |
|---|---|
| New BUD erase block reserved | Pointer to new BUD block |
| Node deletion | Deletion record |
| Commit completed | List of all currently active BUD areas |

### Recovery Procedure

```
1. Load last committed B+ tree from flash (last known-good state)
2. Find the most recent "commit complete" entry in the journal
3. Replay forward from that point:
   a. For each BUD area marked in the journal: replay all insertions
   b. For each deletion entry in the journal: apply the deletion
4. Result: fully consistent tree as of the last operation before power loss
```

Only operations since the last commit need replaying. Commit entries act as **checkpoints**.

---

## 8. Experimental Results

### Test Methodology

- Unpacked Linux kernel 2.6.31.4 source onto a clean 512 MB flash filesystem
- Deleted the unpacked data
- Counted flash I/O operations (in node-size units) with and without TNC

### Table 1 — TNC vs Wandering Tree (varying buffer size and shrink ratio)

| Max TNC Size | Without TNC | With TNC | Shrink Ratio | TNC / No-TNC |
|---|---|---|---|---|
| 5,000 | 2,161,091 | 38,298 | 25% | **1.77%** |
| 10,000 | 2,211,627 | 31,623 | 25% | **1.43%** |
| 25,000 | 2,192,044 | 12,492 | 25% | **0.57%** |
| 5,000 | 2,163,769 | 36,273 | 50% | **1.68%** |
| 25,000 | 2,183,596 | 12,457 | 50% | **0.57%** |
| 5,000 | 2,215,993 | 36,759 | 75% | **1.66%** |
| 25,000 | 2,205,709 | 12,958 | 75% | **0.59%** |

**Key findings:**
- TNC saves **98.23% – 99.43%** of flash operations vs the wandering tree.
- Larger TNC buffer size → more savings (more batching).
- Shrink ratio has **negligible effect** on flash I/O count.

### Table 2 — Effect of Fanout on TNC

| Fanout | Flash ops (MB) | TNC RAM (MB) |
|---|---|---|
| 4 | 8.12 | 10.88 |
| 8 | 3.60 | 6.72 |
| 16 | 1.91 | 5.16 |
| **32** | **1.35** | **4.77** |
| 64 | 2.35 | 7.34 |
| 128 | 3.35 | 6.27 |
| 256 | 4.35 | 7.70 |

**Optimal fanout = 32.** At this point, the product of (nodes in tree) × (node size in bytes) is minimized. Higher fanout makes each node larger (more keys/pointers), which increases write size even though there are fewer nodes.

### Table 3 — TNC RAM Usage vs I/O Size and Fanout

| I/O Size | Fanout 8 | Fanout 16 | Fanout 32 | Fanout 64 |
|---|---|---|---|---|
| 50 MB | 3,302 | 1,456 | 703 | 351 |
| 200 MB | 12,925 | 4,620 | 2,224 | 1,106 |
| 800 MB | 44,948 | 22,070 | 12,273 | 8,527 |

*(Values = max TNC node count with no size limit)*

Higher fanout = fewer nodes in tree = less RAM needed, but each node is larger. At fanout 32, RAM usage and flash I/O are both near their minimum.

---

## 9. Related Work Comparison

### Lazy-Update B+ Tree (LUP) — [On et al., 2009]

- Collects all changes in a **Lazy-Update Pool (LUP)** in memory.
- Writes data in groups when pool fills.
- **Disadvantage:** Every search must first scan the LUP → **lower read speed**.
- Does not discuss power-loss behavior of LUP contents.
- **Advantage:** Node modifications can be grouped more freely (intersecting tree areas), potentially more efficient grouping with less memory.

### B-Tree on NAND — [Wu et al., 2007]

- Changes collected in a **Reservation Buffer**.
- Written to flash as **Index Units** grouped by a Commit Policy.
- Uses a **Node Translation Table** to map nodes to their Index Units.
- **Disadvantage:** Every search must scan both the Node Translation Table and Index Units → slower reads.

### Improved B-Tree with Index Buffer — [Lee et al., 2007]

- Extends [Wu et al.] with an **Index Buffer** that monitors tree modifications.
- If modifications intersect the same node, it merges or deletes redundant ones.
- On commit, groups related units into a single page write.
- More space-efficient merging, but still requires scanning extra structures on read.

### TNC Advantages Over All Three

| Property | LUP | Reservation Buffer | Index Buffer | TNC |
|---|---|---|---|---|
| Fast reads | ✗ (must scan pool) | ✗ (must scan table) | ✗ | ✓ (modified nodes in RAM) |
| Power-loss safe | ✗ (unspecified) | ✓ | ✓ | ✓ |
| Flash op savings | Yes | Yes | Yes | 98–99% |
| Merges concurrent modifications | ✓ | ✓ | ✓ | Partial |

---

## 10. Glossary

| Term | Definition |
|---|---|
| **TNC** | Tree Node Cache — the hybrid B+ tree structure described in this document |
| **UBIFS** | Unsorted Block Image File System — Linux flash filesystem using TNC |
| **JFFS2** | Journalling Flash File System v2 — predecessor to UBIFS |
| **FTL** | Flash Translation Layer — hardware/firmware that maps logical to physical blocks |
| **BUD block** | Erase block reserved exclusively for leaf node writes in UBIFS |
| **Fanout** | Maximum children per B+ tree node (= 2d where d is the tree order) |
| **Wandering tree** | B+ tree variant that writes new nodes instead of modifying in place |
| **Dirty node** | An in-memory TNC node that has been modified but not yet written to flash |
| **Clean node** | An in-memory TNC node that matches its on-flash counterpart |
| **Commit** | The TNC operation that flushes dirty nodes to flash (bottom-up) |
| **Shrink** | TNC operation to free clean nodes from RAM when memory is low |
| **Erase block** | The minimum unit that can be erased on flash (8–256 KB) |
| **Garbage** | A flash location containing an obsolete (superseded) copy of a node |
| **NOR flash** | Flash type with byte-level access; slower writes; supports XIP |
| **NAND flash** | Flash type with page-level access; faster writes/erases; used in mobile storage |
