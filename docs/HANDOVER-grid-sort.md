# Handover -- grid-sort branch (lot GRID)

Mission: IDEA-GRID -- stable counting sort in a dense XZ grid (idea 3 of the
blood-tank study; ideas only, clean-room reimplementation in Blood, no GPL
code or assets copied -- SANG is MIT). New module sang_physics/grid_sort.blood
+ sibling tests, headless proof example examples/grid_sort, docs, commits on
grid-sort, clean tree. Nothing pushed, nothing merged, no consolider /
publier-sang launched.

## Commits

- 483f4db feat(grid-sort): dense grid counting sort module in sang_physics -- module + 18 tests
- a8be4a3 feat(examples): grid_sort headless proof example -- example package + workspace member
- 6681259 docs(grid-sort): API reference, README, skill, changelog, architecture, examples index
- this handover (last commit on the branch)

## Files

New module in sang_physics/ (namespace sang_physics, caps: [], dep math only):

- grid_sort.blood -- GridSortError (InvalidConfig / InvalidInput /
  CapacityFull), GridSortConfig (origin, cell size, cols, rows, capacity),
  GridSort with fixed-capacity buffers (per-cell counts, cell starts,
  pre-sized sorted indices). Three passes per rebuild: count per cell,
  prefix-sum offsets, stable scatter placement with the cell starts as
  cursors restored from the counts at the end. 3D positions (math.Vec3)
  projected on XZ plus 2D math.Vec2 twins; cell iteration (cell_range +
  sorted_indices), radius queries and nearest point against the same
  positions slice, cell_of, order-dependent checksum. Out-of-grid points
  excluded and counted; any failed rebuild leaves the grid empty; zero heap
  allocation per rebuild when capacity holds.
- grid_sort_tests.blood -- 18 tests: config/buffer validation, stability
  within and across cells, duplicates, half-open borders and grid edges,
  negative origins and coordinates, out-of-grid exclusion, explicit capacity
  full, rebuild after moving points, determinism, query_radius parity vs a
  naive reference on seeded cases, nearest tie-breaks, 2D twins, and a
  @budget(max_heap_allocs: 0) zero-allocation proof.

New example examples/grid_sort/ (workspace member, entry grid_sort.main,
caps .Fs .Process .Stdio .Env .Clock, deps sang_physics + math):
package.blood, grid_sort.blood (30 000 seeded points over [-80, 80) into a
grid over [-64, 64) with 2 m cells, 2 000 seeded radius/nearest cases vs a
naive brute-force reference, two identical in-process runs, timings over 5
passes, human report on stdout + timings and machine-load note on stderr +
--json, exit codes 0/4/2/1), grid_sort_tests.blood (3 tests).

Modified: workspace.blood (member examples/grid_sort; 32 -> 33 members,
16 -> 17 examples), docs/api/grid-sort.md (new), docs/api/index.md,
README.md, skills/sang/SKILL.md, docs/CHANGELOG.md, docs/ARCHITECTURE.md,
examples/README.md.

No existing sang_physics core file was modified: the 122 core tests and the
10 000-step checksum are untouched (full suite 140/140).

## Commands and results (reference machine, Blood 0.0.25, release)

- lourd (host load wrapper) ./scripts/blood check -> ok (whole workspace), exit 0
- lourd (host load wrapper) ./scripts/blood test --release sang_physics -> 140/140 pass (122 existing + 18 new, zero regression), exit 0
- lourd (host load wrapper) ./scripts/blood test --release grid_sort -> 3/3 pass, exit 0
- lourd (host load wrapper) ./scripts/blood lint grid_sort -> 0 findings, exit 0
- lourd (host load wrapper) ./scripts/blood lint sang_physics -> exit 1 with 23 pre-existing findings (large_copy_struct advices and silent_catch warnings in body/broadphase/narrowphase/mass/terrain files, all unchanged from the base commit 3393e00); 0 findings mention grid_sort
- python3 scripts/check_docs -> OK, exit 0 (default sang scan). The optional check_docs sang_physics scan still lists 29 pre-existing undocumented core names (BVH_NONE, BvhNode, SlotMap, collide_* ...), none from grid_sort
- lourd (host load wrapper) ./scripts/blood build grid_sort.main --release -o out/grid-sort -> ok, exit 0
- env -u LD_LIBRARY_PATH ./out/grid-sort (twice) -> exit 0 both, byte-identical stdout; --json (twice) -> exit 0 both, byte-identical JSON; --help -> exit 0; bad flag -> exit 2 with usage

Reference run (machine load 5.10 4.74 4.98, shared machine -- context only,
CPU timings, no GPU conclusion): 30 000 points, 19 161 in grid, 10 839
outside, 2 000 seeded cases, 0 mismatches, determinism hash
11886583674655785001 (identical across runs and builds); rebuild best
572827 ns over 5 passes (30 000 points); 200 radius queries per pass best
237474 ns (1187 ns/query).

## Methodology

- Parity: each seeded case compares the grid radius query and nearest lookup
  against a naive brute-force reference over all points (in-grid test via
  cell_of, exact same f32 distance expression dx*dx + dz*dz <= r*r),
  compared as sorted sets; 0 deviations required and obtained over 2 000
  cases. Radius queries scan the cells overlapping the query square with a
  one-cell margin, then filter candidates by exact distance.
- Determinism: the suite runs twice in-process with the same seeds; every
  query result feeds an order-dependent hash; both runs must give the same
  hash (11886583674655785001). Two separate process runs give byte-identical
  stdout and --json output (timings go to stderr only).
- Zero allocation: a @budget(max_heap_allocs: 0) wrapper test pins rebuild +
  radius query + nearest + checksum with pre-reserved buffers.

## Known limits

- XZ plane only (3D positions projected, Y ignored); no 3D cell grid.
- Fixed capacity at construction; more in-grid points fail CapacityFull and
  leave the grid empty.
- Cell math is f64 over f32 inputs; the cell size must stay large relative
  to the coordinate magnitude (f32 precision).
- Radius queries append to a caller Vec; reserve spare capacity to stay
  allocation-free.
- Neighborhood index only; complements the BVH broadphase, not a contact
  broadphase.
- lint sang_physics exits 1 on pre-existing findings in untouched core
  files, and check_docs sang_physics lists pre-existing undocumented core
  names; both pre-date this branch (see above).

## Integration notes

- The module is additive: no existing sang_physics file was modified, so
  merging this branch cannot change existing engine behavior.
- Queries take the same positions slice as the last rebuild; sorted indices
  refer to it -- callers keep their own position storage.
- Do not merge or push without an explicit request; wt/sang-water,
  wt/sang-editor-v0, wt/sang-tasks and the water/cli/editor files are
  off-limits for this branch.
