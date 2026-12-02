-- Regression test: the `prune_interval` parameter must be forwarded to the aggregate function object.
-- Before the fix, the constructor passed an empty parameter array to the base class:
-- `groupConvexHullArray(2)` threw LOGICAL_ERROR 'parameters mismatch', and `-State` types lost the parameter.

-- The parameterized -Array combinator must not throw.
SELECT groupConvexHullArray(2)([(0., 0.), (1., 0.), (0., 1.)]);

-- The unparameterized -Array combinator keeps working.
SELECT groupConvexHullArray([(0., 0.), (1., 0.), (0., 1.)]);

-- The -State type of the parameterized form retains the parameter.
SELECT toTypeName(groupConvexHullState(10)((0., 0.)::Point));

-- The -State type of the unparameterized form has no parameters.
SELECT toTypeName(groupConvexHullState((0., 0.)::Point));

-- Stored-state pipeline: a column typed with the parameter matches what the parameterized -State produces.
DROP TABLE IF EXISTS t_hull_params;
CREATE TABLE t_hull_params (s AggregateFunction(groupConvexHull(10), Point)) ENGINE = Memory;
INSERT INTO t_hull_params SELECT groupConvexHullState(10)(p) FROM (SELECT number % 2 AS k, (number::Float64, (number * number)::Float64)::Point AS p FROM numbers(5)) GROUP BY k;
SELECT wkt(groupConvexHullMerge(s)) FROM t_hull_params;
DROP TABLE t_hull_params;

-- Invalid parameters still rejected at creation time.
SELECT groupConvexHull(0)((0., 0.)::Point); -- { serverError BAD_ARGUMENTS }
SELECT groupConvexHull(-1)((0., 0.)::Point); -- { serverError BAD_ARGUMENTS }
SELECT groupConvexHull(1, 2)((0., 0.)::Point); -- { serverError NUMBER_OF_ARGUMENTS_DOESNT_MATCH }
