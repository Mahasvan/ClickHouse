-- Stored `groupPolygonUnion` states carry pending (not yet folded) inputs. Serialization, deserialization and
-- merge must keep them, including when the merged pending count crosses the flush threshold of 256.

DROP TABLE IF EXISTS t_union_states;
CREATE TABLE t_union_states (k UInt8, s AggregateFunction(groupPolygonUnion, Polygon)) ENGINE = MergeTree ORDER BY k;

-- Three states of 200 disjoint squares each. No state flushes by itself, the merge of two of them does.
INSERT INTO t_union_states
SELECT intDiv(number, 200), groupPolygonUnionState(p)
FROM (SELECT number, [[(number * 10., 0.), (number * 10., 1.), (number * 10. + 1., 1.), (number * 10. + 1., 0.), (number * 10., 0.)]]::Polygon AS p FROM numbers(600))
GROUP BY intDiv(number, 200);

SELECT count() FROM t_union_states;
SELECT polygonAreaCartesian(groupPolygonUnionMerge(s)), length(groupPolygonUnionMerge(s)) FROM t_union_states;
SELECT length(groupPolygonUnionMerge(s)) FROM t_union_states WHERE k < 2;

-- The result of a stored state equals the single-pass union of the same inputs.
SELECT polygonAreaCartesian(groupPolygonUnion(p)), length(groupPolygonUnion(p))
FROM (SELECT [[(number * 10., 0.), (number * 10., 1.), (number * 10. + 1., 1.), (number * 10. + 1., 0.), (number * 10., 0.)]]::Polygon AS p FROM numbers(600));

-- A state with more than 256 inputs stored in a table: some inputs are folded, some are pending.
TRUNCATE TABLE t_union_states;
INSERT INTO t_union_states
SELECT 0, groupPolygonUnionState(p)
FROM (SELECT [[(number * 1., 0.), (number * 1., 1.), (number * 1. + 2., 1.), (number * 1. + 2., 0.), (number * 1., 0.)]]::Polygon AS p FROM numbers(300));
SELECT polygonAreaCartesian(groupPolygonUnionMerge(s)), length(groupPolygonUnionMerge(s)) FROM t_union_states;

-- An empty state merges with a non-empty one.
INSERT INTO t_union_states SELECT 1, groupPolygonUnionState(p) FROM (SELECT [[(0., 0.), (1., 0.), (1., 1.), (0., 0.)]]::Polygon AS p WHERE 0);
SELECT polygonAreaCartesian(groupPolygonUnionMerge(s)), length(groupPolygonUnionMerge(s)) FROM t_union_states;

DROP TABLE t_union_states;
