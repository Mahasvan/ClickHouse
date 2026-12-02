#pragma once

#include <AggregateFunctions/AggregateFunctionGroupPolygonOperations.h>

namespace DB
{

template <typename Point>
struct GroupPolygonUnionPolicy
{
    static constexpr const char * name = "groupPolygonUnion";

    /// Union buffers inputs and folds them in divide-and-conquer order, because incremental one-by-one
    /// union is quadratic in the size of the running union. Intersection does not buffer.
    static constexpr bool uses_buffer = true;

    static bool canSkipAdd(const MultiPolygon<Point> &) { return false; }

    static void combine(const MultiPolygon<Point> & a, const MultiPolygon<Point> & b, MultiPolygon<Point> & result)
    {
        boost::geometry::union_(a, b, result);
    }

    static bool tryShortCircuitMerge(MultiPolygon<Point> &, const MultiPolygon<Point> &) { return false; }
};

template <typename Point>
using AggregateFunctionGroupPolygonUnion = AggregateFunctionGroupPolygonOp<Point, GroupPolygonUnionPolicy<Point>>;

}
