# Implementation Prompt: TNC (Tree Node Cache) — Improved B+ Tree for Flash Storage

## Overview

You are tasked with implementing the **Tree Node Cache (TNC)** algorithm, an improved B+ tree data structure optimized for flash memory storage. This algorithm was developed at the University of Szeged and is currently used in the **UBIFS** (Unsorted Block Image File System) in the Linux kernel mainline.

The core problem it solves: standard B+ trees require in-place node modification, which is catastrophic for flash memory (limited ~100,000 erase cycles per block, requiring full block erasure to overwrite even a few bytes). TNC solves this by caching modifications in RAM and batching flash writes, saving **98–99% of flash I/O operations**.

---

## Background You Must Understand

### Flash Memory Constraints

- Flash cannot overwrite in place — it must **erase an entire block** (typically 8–256 KB) before writing.
- Each erase block has a lifetime of ~100,000 erase cycles.
- Writing even a single pointer update naively requires erasing and rewriting an entire block.
- This makes standard B+ trees (used in ext2/3, NTFS, FAT) unsuitable for raw flash.

### Why Not Wandering Tree Alone?

The wandering tree (used in LogFS) solves in-place writes by writing a **new node** instead of modifying the old one, then propagating pointer updates up to the root. This means every insert causes **O(log n)** new flash nodes to be written — still expensive. TNC improves this dramatically.

---

## What You Are Building

### The TNC Data Structure

TNC is a **hybrid B+ tree** — it exists **partly in RAM, partly on flash**:

- When the filesystem is **unmounted**: the entire tree lives on flash in standard B+ tree format.
- When **mounted/active**: index nodes are selectively loaded into RAM as needed, forming a working cache.

Each **in-memory node** stores:
- `clean` flag — whether it has been modified since being loaded from flash.
- `flash_address` — the location on flash where this node was last written. Used to write back its address into the parent if evicted unmodified, or to mark old location as garbage after writing a new version.
- `children[]` — pointers to child nodes, each tagged with whether the child is **in memory** or **on flash** (with its flash address).

**Invariant (must always hold):**
> If an index node is in RAM, its children may be in RAM or on flash.
> If an index node is NOT in RAM, ALL of its children are on flash.

---

## Operations to Implement

### 1. Search (Read)

```
search(key):
  p = load root into memory
  loop:
    if p is leaf with key → return p
    find child subtree at p for key
    if child is in memory → p = child, continue
    else → load child from flash into memory, mark it as memory node in p, p = child
```

### 2. Insert (Write)

```
insert(key, data):
  1. Write leaf node data immediately to flash BUD area
     (BUD = reserved erase blocks for leaf nodes only, aids recovery)
  2. Load into memory all index nodes that need modification (usually just 1)
  3. Apply B+ tree structural changes in memory only
  4. Mark all touched index nodes as DIRTY
```

Key insight: **no flash write happens to index nodes during insert**. Changes accumulate in memory.

### 3. Delete

```
delete(key):
  1. Load into memory all index nodes that need modification (usually just 1)
  2. Apply B+ tree structural changes in memory
  3. Mark all touched index nodes as DIRTY
```

### 4. Commit (Dirty-cache Flush)

This is the operation that actually persists dirty index nodes to flash. It must be called periodically (on buffer full, on unmount, or on low-memory conditions).

```
commit():
  loop while dirty nodes exist:
    find dirty index node n with NO dirty children (bottom-up order)
    write new node n to flash (including its children's current flash addresses)
    mark old flash location of n as GARBAGE
    update n's in-memory flash_address to the new location
    mark parent of n as DIRTY (cascade upward)
    mark n as CLEAN
```

### 5. Clean-cache Eviction (Memory Pressure)

When memory is low, evict **unmodified** (clean) nodes that have **no in-memory children**:

```
evict_clean():
  loop until enough memory freed:
    find clean index node where ALL children are on flash
    write its flash_address back into its parent's pointer
    free the node from memory
```

---

## Power Loss Safety

TNC must be combined with a **journal** to survive sudden power loss (embedded systems can lose power at any time). The journal records:

- A pointer to newly reserved **BUD erase blocks** (leaf node storage areas)
- An entry for each **node deletion**
- An entry after each **commit** listing all still-active BUD areas

**Recovery procedure after power loss:**

1. Start from the last successfully committed B+ tree on flash.
2. Scan the journal from the last commit entry forward.
3. Replay all node insertions (from BUD areas noted in journal) and deletions (from journal entries) into memory.

---

## Key Configuration Parameters

| Parameter | Description | Effect |
|---|---|---|
| `TNC buffer size` | Max RAM nodes TNC can hold | Larger = more batching = fewer flash ops |
| `Shrink ratio` | % of nodes freed during eviction | Minimal effect on flash op count per experiments |
| `Fanout` (2d) | Max children per B+ node | Optimal value is **32** — minimizes total flash I/O size |

**Experimental results** (from the paper, for reference):
- TNC with buffer size 25,000 nodes and shrink ratio 25% used only **0.57%** of the flash operations required by the wandering tree alone.
- Optimal fanout of 32 minimized flash operation size to **1.35 MB** vs 8.12 MB at fanout 4.

---

## Implementation Checklist

- [ ] B+ tree node structure with `clean` flag, `flash_address`, and typed child pointers (memory vs flash)
- [ ] Search operation with lazy loading from flash into memory cache
- [ ] Insert: leaf to flash BUD immediately, index changes only in memory + mark dirty
- [ ] Delete: index changes in memory + mark dirty
- [ ] Commit: bottom-up dirty node flush, garbage marking, parent cascade
- [ ] Clean eviction: free unmodified nodes with all-flash children
- [ ] Journal: entries for BUD allocations, deletions, and commit checkpoints
- [ ] Power-loss recovery: replay from last commit using journal
- [ ] B+ tree invariant enforcement during splits and merges
- [ ] Configurable fanout (default: 32), buffer size, and shrink ratio

---

## What NOT to Do

- Do NOT use in-place modification of flash nodes — always write a new node and mark old as garbage.
- Do NOT write index node changes directly to flash on every insert/delete — batch them via dirty cache.
- Do NOT store leaf nodes and index nodes in the same erase blocks (UBIFS uses separate BUD blocks for leaves).
- Do NOT allow a parent node to be in memory while its grandchildren are in memory but the intermediate child is on flash (violates the TNC invariant).

---

## Reference

Based on: *"An Improved B+ Tree for Flash File Systems"* by Ferenc Havasi, University of Szeged. Published in SOFSEM 2011, LNCS 6543, pp. 297–307. Implemented in UBIFS, Linux kernel mainline.

See `TNC_context.md` for detailed data structure diagrams, operation pseudocode, and experimental data.
