# Core.BitPathTrie: the static path trie (format)

Covers the baked layout of `oc::BitmapPathTrie` (builder) and `oc::BitmapPathTrieView` (lookup, iteration): node layout, bucket
encoding, case handling, limits. The API and the test are in [CONTEXT.md](CONTEXT.md).

**Code:** `Code/Core/Public/BitPathTrie.ixx`.

## Scope

A static trie (build once, read many) for file paths, laid out to bake offline and memory-map. `BitmapPathTrie` builds the
storage; `BitmapPathTrieView` looks up and iterates it, whether the storage is owned or memory-mapped.

## Layout

* Paths use a 64-symbol alphabet (6 bits per symbol). The trie is case-insensitive: uppercase folds to the lowercase symbol.
  The original case is stored separately, so canonical paths can be rebuilt. Characters outside the alphabet are refused on
  insert and never match on lookup.
* Every node is 16 bytes. An internal node stores a 64-bit child mask. Children are contiguous, so the child for symbol `s` is
  `firstChild + popcnt(mask & ((1 << s) - 1))`.
* Bit 0 of the mask is the end symbol: a key ends at this node. That child is always the first child, so a key may be a prefix
  of another key (`a.txt` / `a.txt.bin`).
* A node stores up to 5 symbols of path compression inline. The branch symbol is implicit (it is the child's position); only its
  case is stored, in the child.
* A leaf reuses the mask for 9 more inline symbols (14 in total). Longer endings go to the symbol pool.
* A subtree with at most `BitmapPathTrie::MaxBucketKeys` (127) keys is stored as a **bucket**: a sorted list of front-coded
  entries in the symbol pool. Each entry is a header (symbols to drop from the end of the previous entry, and the number of new
  symbols; the split is chosen per bucket to minimise size) followed by the new symbols. The first entry has no header; its
  length is in the node. A lookup scans linearly, starting at a split entry near the middle when the query sorts after it.
* The symbol pool is a 6-bit symbol stream. Its case stream is written only when some path has an uppercase character.
* Lookups compare up to 5 (label) or 9 (leaf / tail) symbols at once, by xor-ing packed symbol words.
* Nodes and bucket entries shared by several keys store one case (the first key's, in symbol order). Keys whose case differs get
  a list of positions to flip, in a sparse case-exception table.
* Limits: paths up to 511 characters, 67 million paths.

## Keys

`OC_PATH_TRIE_IMPLICIT_KEYS` (defined at the top of the file, on by default): the key of a path is its position in symbol order.
Leaves store the key; buckets store the key of their first entry. Data indexed by the caller's ids must be reordered with
`orderedKeys()`. With the define off, the id passed to `insert()` is the key: stored in the leaf, or bit-packed in a separate
bucket key array.
