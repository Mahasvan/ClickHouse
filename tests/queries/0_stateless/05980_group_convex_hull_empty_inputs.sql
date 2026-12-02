-- Empty geometry inputs must not corrupt the hull. Before the fix, empty rings, linestrings and polygons
-- accumulated as zero-vertex shells, and `boost::geometry::convex_hull` over only zero-vertex ranges never
-- assigned its extreme points: the output ring contained uninitialized coordinates.

-- All-empty inputs produce a deterministic empty result. The exact output must not depend on stack garbage:
-- before the fix these could return random coordinates.
SELECT wkt(groupConvexHull(r)) FROM (SELECT []::Ring AS r);
SELECT wkt(groupConvexHull(r)) FROM (SELECT arrayJoin([[]::Ring, []::Ring]) AS r);
SELECT wkt(groupConvexHull(ls)) FROM (SELECT []::LineString AS ls);
SELECT wkt(groupConvexHull(p)) FROM (SELECT [[]]::Polygon AS p);
SELECT wkt(groupConvexHull(mp)) FROM (SELECT [[[]]]::MultiPolygon AS mp);
SELECT wkt(groupConvexHull(mls)) FROM (SELECT [[]]::MultiLineString AS mls);

-- Empty inputs inside a mixed group contribute nothing: the hull equals the hull of the nonempty inputs alone.
SELECT 'mixed', wkt(groupConvexHull(g)) FROM
(
    SELECT []::Ring::Geometry AS g
    UNION ALL SELECT (1., 2.)::Point::Geometry
);

-- The prune path with empty inputs: pruning must not resurrect garbage either.
SELECT wkt(groupConvexHull(3)(r)) FROM (SELECT []::Ring AS r FROM numbers(10));

-- Empty result of an all-empty group by key.
SELECT grp, wkt(groupConvexHull(r)) FROM (SELECT number % 2 AS grp, []::Ring AS r FROM numbers(4)) GROUP BY grp ORDER BY grp;
