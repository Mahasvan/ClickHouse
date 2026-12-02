-- NaN and infinite coordinates must be rejected at input. The Boost.Geometry overlay and hull algorithms have no
-- defined behavior for them and returned silently wrong results.

SELECT groupConvexHull((nan, 0.)::Point); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupConvexHull((0., inf)::Point); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupConvexHull((0., -inf)::Point); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupConvexHull([(0., 0.), (nan, 1.)]::LineString); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupConvexHull([[(0., 0.), (1., 0.), (inf, 1.), (0., 0.)]]::Polygon); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }

SELECT groupPolygonUnion([(0., 0.), (1., 0.), (nan, 1.), (0., 0.)]::Ring); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupPolygonUnion([[(0., 0.), (1., 0.), (inf, 1.), (0., 0.)]]::Polygon); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupPolygonUnion([[[(0., 0.), (1., 0.), (1., nan), (0., 0.)]]]::MultiPolygon); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }

SELECT groupPolygonIntersection([(0., 0.), (1., 0.), (nan, 1.), (0., 0.)]::Ring); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupPolygonIntersection([[(0., 0.), (1., 0.), (inf, 1.), (0., 0.)]]::Polygon); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT groupPolygonIntersection([[[(0., 0.), (1., 0.), (1., -inf), (0., 0.)]]]::MultiPolygon); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }

-- A bad row among valid rows is still rejected.
SELECT groupPolygonUnion(p) FROM
(
    SELECT [[(0., 0.), (1., 0.), (1., 1.), (0., 0.)]]::Polygon AS p
    UNION ALL SELECT [[(0., 0.), (nan, 0.), (1., 1.), (0., 0.)]]::Polygon
); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }

-- Large finite coordinates are valid input.
SELECT wkt(groupConvexHull(p)) FROM (SELECT arrayJoin([(0., 0.), (1e300, 0.), (0., 1e300)]::Array(Point)) AS p);
