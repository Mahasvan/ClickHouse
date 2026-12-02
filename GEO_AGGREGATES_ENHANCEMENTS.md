# Geo aggregate functions: correctness and performance enhancements

Date: 2026-12-02. Branch: `geo-aggregates-fixes`. Base: the merge of upstream master into
`group-polygon-functions` (commit `547e00681b3`). Audience: future maintainers of this branch and
reviewers of the follow-up pull request.

This document describes every enhancement made on top of the original implementation of
`groupPolygonUnion`, `groupPolygonIntersection`, and `groupConvexHull`, the evidence for each change,
and the verification that backs it.

## Why this branch exists

The original implementation was correct for ordinary inputs but had four classes of problems:

1. Correctness defects that produced garbage results or exceptions for edge-case inputs.
2. A quadratic accumulation algorithm in `groupPolygonUnion` — the same algorithm PostGIS documents
   as the slow path (`ST_MemUnion`).
3. State serialization as WKT text — large, slow, and lossy-looking to operators, with a release
   deadline because the state format freezes once users store states in materialized views.
4. Missing input validation: NaN and infinite coordinates reached Boost.Geometry overlay and hull
   algorithms, whose behavior is undefined for them.

The detailed evidence lives in `tmp/geo_aggregates_findings_report.md`, `tmp/postgis_sota_comparison.md`
(recommendations R1–R11), and `tmp/pr_review_report.md`. The final adversarial review of this branch
is `tmp/final_review.md`.

## Enhancements

### 1. Buffered divide-and-conquer union (the performance fix)

`groupPolygonUnion` no longer unions each input row into the running result one at a time. Inputs
collect in a `pending` buffer inside the aggregation state. When the buffer reaches 256 entries
(`kUnionBufferSize`), `flushPending` folds it in one pass:

- The buffer is sorted by the x-coordinate of each geometry's envelope center, so neighbors in the
  fold are spatially close and their unions stay small. GEOS uses an STRtree for the same effect.
- The sorted geometries are unioned as a balanced pairwise tree: pairs merge, then pairs of pairs,
  and so on. Union is associative and commutative, so the tree order changes only floating-point
  rounding noise, never the semantics.
- The tree result merges into the accumulated union once per flush.

Why this matters: incremental union is quadratic in the size of the running union because every row
pays for overlay against everything accumulated so far. In the balanced tree, the total work at each
level stays proportional to the total input size. This is the algorithm PostGIS `ST_Union` uses
(GEOS cascaded union) and Apache Sedona uses for the same reason.

`merge` of two states exploits the same structure: the other state's accumulated geometry joins the
pending buffer as one more input, and one balanced fold merges everything, instead of one union per
merged state.

`groupPolygonIntersection` does not buffer. Intersection shrinks monotonically, so batching cannot
reduce the work: every input must be overlaid with the running intersection anyway.

Measured results (macOS arm64, `clickhouse local --max_threads=1`, wall time, full methodology and
benchmark scripts in `tmp/perf_results.md`):

| Workload | before | after | speedup |
|---|---|---|---|
| Union growth, N=1000 circles in a chain | 1.69 s | 0.70 s | 2.4x |
| Union growth, N=3000 | 38.80 s | 3.12 s | 12.4x |
| Union growth, N=5000 | 147.49 s | 6.57 s | 22.5x |
| Union saturated grid (no growth) | 0.53 s | 0.55 s | none (expected) |
| Merge of 2000 stored states | 12.71 s | 6.93 s | 1.8x |

The gap widens with input size, which is the signature of quadratic versus near-linear scaling.
Results are bit-identical in the single-pass workloads; merge ordering changes only rounding noise
in the least significant digits, which is documented behavior.

### 2. Binary state serialization (the format fix, time-sensitive)

Serialized aggregation states now use a compact binary layout instead of WKT text: counts as
variable-length unsigned integers, coordinates as little-endian IEEE-754 doubles. Points inside one
ring are contiguous plain structs, so a ring serializes as one bulk copy on little-endian platforms
(the same pattern `groupArray` uses). The big-endian element-wise path is kept for correctness.

Measured: states are 2.24x smaller (1,042,237 B versus 2,337,803 B for the same 1000-circle
aggregation) and the serialize round-trip is about 2.5x faster. The round-trip measurement includes
the aggregation itself, so the serialization-only improvement is larger.

This had to happen before release because the state format freezes once users store states in
materialized views. There is no format version field because the feature has no release yet, so no
state in the old format can exist outside development builds.

Deserialization is hardened against crafted input — states can be fabricated in SQL through `unhex`,
so the bytes are untrusted:

- Counts are validated against sanity bounds before use (`kMaxPolygonsInState` = 2^22,
  `kMaxPointsInRing` = 2^26, pending count limited to twice the buffer size).
- No allocation is sized by an untrusted count before the corresponding bytes are read: polygons and
  holes grow one at a time, so a corrupt count fails fast at the first EOF instead of amplifying a
  few input bytes into a multi-gigabyte allocation.
- Coordinates are validated finite inside `readRingBinary` (see enhancement 4).
- Truncated and malformed input raises `ATTEMPT_TO_READ_AFTER_EOF`, `CANNOT_READ_ALL_DATA`, or
  `INCORRECT_DATA` — clean exceptions, never garbage or memory amplification.

Test `05984_group_geo_aggregates_corrupt_state` covers nine hostile inputs plus a valid round-trip.

### 3. NaN and infinity validation

All three functions now reject NaN and infinite coordinates with `ILLEGAL_TYPE_OF_ARGUMENT`, using
the same error messages as `ColumnToPointsConverter` (the validation the scalar geo functions already
performed). The check runs once per input row at extraction time and once per ring at
deserialization time, because crafted states are the one path that bypasses input extraction.
Without this, such coordinates flowed into Boost.Geometry algorithms whose preconditions they
violate — silently wrong results, and in the old format a NaN poisoned the state so it could never
deserialize again.

Test: `05981_group_geo_aggregates_nan_input`.

### 4. Convex hull correctness fixes

- Empty inputs (empty rings, empty polygons, empty multi-geometries) are skipped instead of
  accumulated. `boost::geometry::convex_hull` over only zero-vertex ranges never assigns its extreme
  points, so the output ring contained uninitialized coordinates. Test: `05980_group_convex_hull_empty_inputs`.
- Holes are dropped at accumulation time. Hole vertices lie inside the outer ring, so they can never
  affect the hull; keeping them only wasted memory.
- `prune_interval` now actually reaches the accumulator. The original factory dropped the parameters
  on the floor during construction, so `groupConvexHull(10)(...)` threw `LOGICAL_ERROR`. Test:
  `05979_group_convex_hull_prune_interval_parameters`.
- `prune_interval` is excluded from state-type identity through a `haveSameStateRepresentationImpl`
  override. Pruning is mathematically exact (`conv(A ∪ B) = conv(conv(A) ∪ conv(B))`), so the
  parameter cannot change results, and users must be able to merge the same stored states with
  different pruning aggressiveness. Test: `05961_group_convex_hull_merge_stored_states`.
- Self-referential `push_back` on column offsets in empty-result insertion replaced with
  `insertDefault` (use-after-reallocation bug).

### 5. Merge-side improvements

- Union merge: one balanced tree fold for all operands instead of one union per merged state (see
  enhancement 1).
- `serialize` never mutates state in any of the three functions. The hull computes its compact form
  into a local geometry during serialization; the union ships the pending buffer verbatim. This
  matters because `serialize` can run concurrently on a shared state when several queries read the
  same column of a `Memory` table.
- `insertResultInto` may flush the pending buffer — the one place where mutation is contract-safe,
  because aggregation for the group is complete and the flush preserves semantics. Verified against
  the aggregator internals: `ensureOwnership` deep-copies states before any shared-state
  finalization, and 40 concurrent queries merging the same stored state produce one identical
  correct result.

### 6. Documentation fixes

- `groupPolygonIntersection` documents its empty-input semantics: empty geometries are skipped and
  do not force an empty result — a deliberate deviation from strict set algebra, because empty
  inputs in real data usually mean missing data, not empty geometry. Once the intersection collapses
  to empty through genuine non-overlap, it stays empty.
- `groupConvexHull` documents that holes are ignored.
- All comments passed an STE-100 concision pass: one fact per sentence, no narrative, invariants
  and contracts kept.

### 7. Test repairs necessitated by the format change

- `03905-group_convex_hull` and `05876_group_geo_aggregates_named_types` embedded hex-encoded
  serialized states in the old WKT format; regenerated or updated to match the binary format and its
  error codes (`INCORRECT_DATA` instead of `TOO_LARGE_STRING_SIZE` — arguably the more accurate code).
- `tests/integration/test_user_defined_object_persistence/test.py`: the assertion on the exact
  unknown-function error message broke because the `ST_Union` alias now appears in the
  "Maybe you meant" suggestions between the two matched substrings. The assertion now matches both
  substrings independently, which is the same pattern the test already used elsewhere.

## Verification status

- All 11 stateless tests pass on the final build: `03903`, `03904`, `03905`, `05876`, `05961`,
  `05979`, `05980`, `05981`, `05982`, `05983`, `05984`.
- Final adversarial review (`tmp/final_review.md`): zero blockers, zero majors. Three minors found
  and fixed in the final pass (inner-ring allocation amplification, fragile `getName()` usage,
  intersection accepting crafted pending payloads). Eight nits documented as conscious tradeoffs.
- Performance numbers above are from a clean full rebuild, not incremental objects.

## Deliberately not done (follow-ups, documented in the PostGIS comparison)

- R5: per-row bounding-box disjointness pre-check for intersection.
- R6: bulk column conversion in `add` (replaces per-row `Field` materialization — the largest
  remaining per-row cost, but a medium-risk refactor).
- R8: input validity hardening (`is_valid` pre-check or snap-rounded overlay for self-intersecting
  input).
- R9: coverage-union fast path for disjoint-or-touching inputs.
- K=256 buffer size was not tuned by measurement; the speedup comes from the tree structure, not the
  constant.
