-- `groupPolygonUnion` buffers inputs and folds them in a divide-and-conquer order every 256 inputs.
-- The results must not depend on whether the buffer flushes, on the input order, or on the number of flushes.

-- 300 unit squares of height 1 and width 2 chain-overlap along x: the union is the rectangle [0, 301] x [0, 1].
-- Run once with 300 inputs (the buffer flushes once and keeps 44 inputs pending) and once with 20 inputs.
SELECT polygonAreaCartesian(groupPolygonUnion(p)), length(groupPolygonUnion(p))
FROM (SELECT [[(number * 1., 0.), (number * 1., 1.), (number * 1. + 2., 1.), (number * 1. + 2., 0.), (number * 1., 0.)]]::Polygon AS p FROM numbers(300));

SELECT polygonAreaCartesian(groupPolygonUnion(p)), length(groupPolygonUnion(p))
FROM (SELECT [[(number * 1., 0.), (number * 1., 1.), (number * 1. + 2., 1.), (number * 1. + 2., 0.), (number * 1., 0.)]]::Polygon AS p FROM numbers(20));

-- The same inputs in reverse order.
SELECT polygonAreaCartesian(groupPolygonUnion(p)), length(groupPolygonUnion(p))
FROM (SELECT [[(number * 1., 0.), (number * 1., 1.), (number * 1. + 2., 1.), (number * 1. + 2., 0.), (number * 1., 0.)]]::Polygon AS p FROM numbers(300) ORDER BY number DESC);

-- 1000 disjoint squares stay 1000 separate polygons after several flushes.
SELECT polygonAreaCartesian(groupPolygonUnion(p)), length(groupPolygonUnion(p))
FROM (SELECT [[(number * 10., 0.), (number * 10., 1.), (number * 10. + 1., 1.), (number * 10. + 1., 0.), (number * 10., 0.)]]::Polygon AS p FROM numbers(1000));

-- Ring and MultiPolygon inputs go through the same buffer.
SELECT polygonAreaCartesian(groupPolygonUnion(r)), length(groupPolygonUnion(r))
FROM (SELECT [(number * 1., 0.), (number * 1., 1.), (number * 1. + 2., 1.), (number * 1. + 2., 0.), (number * 1., 0.)]::Ring AS r FROM numbers(300));

SELECT polygonAreaCartesian(groupPolygonUnion(mp)), length(groupPolygonUnion(mp))
FROM (SELECT [[[(number * 1., 0.), (number * 1., 1.), (number * 1. + 2., 1.), (number * 1. + 2., 0.), (number * 1., 0.)]]]::MultiPolygon AS mp FROM numbers(300));

-- Several groups with more than one flush each.
SELECT k, polygonAreaCartesian(groupPolygonUnion(p)), length(groupPolygonUnion(p))
FROM (SELECT number % 3 AS k, [[(number * 1., 0.), (number * 1., 1.), (number * 1. + 1., 1.), (number * 1. + 1., 0.), (number * 1., 0.)]]::Polygon AS p FROM numbers(1500))
GROUP BY k ORDER BY k;
