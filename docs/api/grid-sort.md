# Dense grid counting sort -- `sang_physics` `grid_sort.blood`

Stable counting sort in a dense XZ grid: a reusable neighborhood index for
many mobile points, rebuilt from positions with three linear passes and no
hash table or tree. Pure Blood: no FFI, no GPU, no clock, no global
randomness; the only dependency is `math` (`caps: []`). Namespace
`sang_physics`, file `sang_physics/grid_sort.blood`, tests in
`sang_physics/grid_sort_tests.blood`.

## How it works

Each rebuild runs three passes over the points:

1. **Count** -- every point is mapped to its cell (row-major index
   `cell = row * cols + col`); per-cell counts accumulate in a fixed buffer,
   and points outside the grid are counted apart (`outside_count`).
2. **Prefix** -- the counts are prefix-summed into cell start offsets:
   `starts[c]..starts[c + 1]` will hold cell `c` in the sorted buffer.
3. **Place** -- the point indices are scattered stably into the sorted
   buffer: `starts[c]` serves as the cursor of cell `c`, so the points
   of one cell keep their input order and cells are laid out in ascending
   cell order. The cursors are then restored from the counts, so every
   rebuild starts from clean bounds.

Cell math runs in f64 over the f32 inputs (`floor((v - origin) * inv_cell)`),
so cell borders stay exact; cells are half-open rectangles
`[origin + k*cell_size, origin + (k+1)*cell_size)`.

## Guarantees

- **Determinism**: the same positions give the same offsets and the same
  sorted indices, bit for bit; `GridSort.checksum` pins the whole state
  (cell count, starts, sorted indices, outside count) with an
  order-dependent hash.
- **Zero allocation**: all buffers are reserved at construction
  (`GridSort.new`) or provided by the caller (`GridSort.with_buffers`); a
  rebuild allocates zero heap when the in-grid points fit the capacity
  (pinned by a `@budget(max_heap_allocs: 0)` test).
- **Explicit failures**: typed `GridSortError` -- `InvalidConfig`
  (configuration or buffer sizes), `InvalidInput` (non-finite position or
  query point, negative radius, too many points, cell out of range),
  `CapacityFull` (more in-grid points than the capacity). Any failed
  rebuild leaves the grid empty.
- **Out-of-grid points** are excluded from the sorted buffer and counted in
  `GridSort.outside_count` -- explicit, never silent.

## API

### Configuration and construction

| Item | Signature |
|---|---|
| `GridSortConfig` | struct: `origin_x`, `origin_z`, `cell_size` (f32), `cols`, `rows` (u32), `capacity` (u64, max in-grid points per rebuild) |
| `GridSort.new` | `(config: GridSortConfig) -> GridSort fails { GridSortError }` -- owns its buffers, all reserved up front |
| `GridSort.with_buffers` | `(config, move counts: Vec<u32>, move starts: Vec<u32>, move sorted: Vec<u32>) -> GridSort fails { GridSortError }` -- caller-provided buffers; counts len must equal `cols * rows`, starts len `cols * rows + 1`; sorted is grown to len `capacity` at construction |

Validation: finite origin, finite positive cell size, at least one column
and row, cell count and capacity fitting in u32.

### Rebuild

| Item | Signature |
|---|---|
| `GridSort.rebuild` | `(mut g, positions: [math.Vec3]) -> u64 fails { GridSortError }` -- 3D positions projected on the XZ plane (Y up, ignored); returns the in-grid count |
| `GridSort.rebuild_2d` | `(mut g, positions: [math.Vec2]) -> u64 fails { GridSortError }` -- 2D positions, x/y read as world x/z |

Positions must be finite; out-of-grid points are excluded and counted.
Queries take the same positions slice as the last rebuild -- the sorted
indices refer to it.

### Queries

| Item | Signature |
|---|---|
| `GridSort.cell_range` | `(g, cell: u32) -> (u64, u64) fails { GridSortError }` -- `[start, end)` bounds of a cell in the sorted buffer |
| `GridSort.sorted_indices` | `(g) -> [u32]` -- the sorted point indices, cell by cell in ascending cell order; iterate a cell with `cell_range` |
| `GridSort.query_radius` | `(g, positions: [math.Vec3], x, z, radius: f32, mut out: Vec<u32>) -> u64 fails { GridSortError }` -- appends the in-grid points within `radius` (exact XZ distance <= radius) and returns how many |
| `GridSort.query_radius_2d` | 2D twin over `[math.Vec2]` |
| `GridSort.nearest` | `(g, positions: [math.Vec3], x, z, max_dist: f32) -> Option<u32> fails { GridSortError }` -- nearest in-grid point within `max_dist`, ties keep the lowest index |
| `GridSort.nearest_2d` | 2D twin over `[math.Vec2]` |
| `GridSort.cell_of` | `(g, x: f32, z: f32) -> Option<u32>` -- cell of a position, `.None` when outside or non-finite |

Radius queries scan the cells overlapping the query square with a one-cell
margin (so no in-radius point is missed despite rounding at cell borders),
then filter candidates by exact distance. `out` keeps its capacity:
reserve enough spare capacity to stay allocation-free.

### Accessors

| Item | Returns |
|---|---|
| `GridSort.len` | sorted (in-grid) point count of the last rebuild |
| `GridSort.outside_count` | excluded out-of-grid points of the last rebuild |
| `GridSort.cell_count` | number of cells (`cols * rows`) |
| `GridSort.capacity` | max in-grid points per rebuild |
| `GridSort.cols`, `GridSort.rows`, `GridSort.cell_size`, `GridSort.origin_x`, `GridSort.origin_z` | configuration |
| `GridSort.checksum` | order-dependent hash of cell count, starts, sorted indices and outside count; allocates nothing |

## Limits

- XZ plane only: 3D positions are projected (Y ignored); there is no 3D
  cell grid.
- Fixed capacity chosen at construction; more in-grid points than the
  capacity fail with `CapacityFull` (a failed rebuild leaves the grid
  empty).
- Cell assignment is f64 math over f32 inputs; the cell size must stay
  large enough relative to the coordinate magnitude (f32 precision).
- Radius queries append to a caller `Vec`; reserve spare capacity to stay
  allocation-free.
- This is a neighborhood index for many mobile points; it complements the
  BVH broadphase (`broadphase.blood`) and is not a contact broadphase.

## Proof example

`examples/grid_sort` builds 30 000 seeded points over `[-80, 80)` into a
grid over `[-64, 64)` (2 m cells, 64x64), then compares 2 000 seeded
radius queries and nearest-point lookups against a naive brute-force
reference (zero deviation required), proves determinism with two identical
in-process runs (same hash), and measures rebuild/query times over several
passes. Human report on stdout (deterministic lines), timings and
machine-load note on stderr, one deterministic JSON object with `--json`,
exit codes 0 (all pass) / 4 (deviation) / 2 (usage) / 1 (runtime error).

## Tests

```sh
./scripts/blood test --release sang_physics   # 140 tests (122 core + 18 grid_sort)
./scripts/blood test --release grid_sort      # 3 example tests
./scripts/blood lint grid_sort
```
