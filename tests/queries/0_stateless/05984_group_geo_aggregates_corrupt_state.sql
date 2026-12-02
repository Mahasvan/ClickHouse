-- Corrupt or hostile serialized states must fail with clean exceptions, never garbage or memory amplification.
-- States can be crafted in SQL through `unhex`, so the bytes are untrusted input.

-- NaN coordinates in the accumulated geometry of a union state.
SELECT groupPolygonUnionMerge(unhex('01010200000000000000000000000000000000000000000000f87f00000000000000000000')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError INCORRECT_DATA }

-- Infinite coordinates in the accumulated geometry of a union state.
SELECT groupPolygonUnionMerge(unhex('01010200000000000000000000000000000000000000000000f07f00000000000000000000')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError INCORRECT_DATA }

-- NaN coordinates inside the pending buffer of a union state.
SELECT groupPolygonUnionMerge(unhex('00010102000000000000f87f00000000000000000000000000000000000000000000000000')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError INCORRECT_DATA }

-- NaN coordinates in a convex hull state (the hull layout has no pending buffer, so the state ends after the geometry).
SELECT groupConvexHullMerge(unhex('01010200000000000000000000000000000000000000000000f87f000000000000000000')::AggregateFunction(groupConvexHull, Polygon)); -- { serverError INCORRECT_DATA }

-- NaN coordinates in an intersection state.
SELECT groupPolygonIntersectionMerge(unhex('01010200000000000000000000000000000000000000000000f87f00000000000000000000')::AggregateFunction(groupPolygonIntersection, Polygon)); -- { serverError INCORRECT_DATA }

-- Truncated state.
SELECT groupPolygonUnionMerge(unhex('01')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError ATTEMPT_TO_READ_AFTER_EOF }

-- Empty input.
SELECT groupPolygonUnionMerge(unhex('')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError CANNOT_READ_ALL_DATA }

-- Polygon count above the sanity limit (2^23 > 2^22).
SELECT groupPolygonUnionMerge(unhex('0180808004')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError INCORRECT_DATA }

-- Maximum allowed count followed by EOF: fails fast at the first read, no memory amplification.
SELECT groupPolygonUnionMerge(unhex('0180808002')::AggregateFunction(groupPolygonUnion, Polygon)); -- { serverError ATTEMPT_TO_READ_AFTER_EOF }

-- Intersection never buffers inputs, so a nonzero pending count means a crafted state.
SELECT groupPolygonIntersectionMerge(unhex('0001010400000000000000000000000000000000000000000000f03f0000000000000000000000000000f03f000000000000f03f0000000000000000000000000000000000')::AggregateFunction(groupPolygonIntersection, Polygon)); -- { serverError INCORRECT_DATA }

-- A valid state still round-trips: one unit square ring, no holes, no pending.
SELECT wkt(groupPolygonUnionMerge(unhex('01010500000000000000000000000000000000000000000000f03f0000000000000000000000000000f03f000000000000f03f0000000000000000000000000000f03f000000000000000000000000000000000000')::AggregateFunction(groupPolygonUnion, Polygon)));
