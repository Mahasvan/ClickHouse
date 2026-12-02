#pragma once

#include <AggregateFunctions/AggregateFunctionGroupPolygonOperations.h>

namespace DB
{

template <typename Point>
struct GroupPolygonIntersectionPolicy
{
    static constexpr const char * name = "groupPolygonIntersection";

    /// Intersection shrinks monotonically, so buffering inputs cannot reduce the work: every input must
    /// be overlaid with the running intersection anyway, and the running intersection only gets smaller.
    static constexpr bool uses_buffer = false;

    static bool canSkipAdd(const MultiPolygon<Point> & accumulated) { return accumulated.empty(); }

    static void combine(const MultiPolygon<Point> & a, const MultiPolygon<Point> & b, MultiPolygon<Point> & result)
    {
        boost::geometry::intersection(a, b, result);
    }

    static bool tryShortCircuitMerge(MultiPolygon<Point> & lhs, const MultiPolygon<Point> & rhs)
    {
        if (lhs.empty())
            return true;
        if (rhs.empty())
        {
            lhs.clear();
            return true;
        }
        return false;
    }
};

template <typename Point>
using AggregateFunctionGroupPolygonIntersection = AggregateFunctionGroupPolygonOp<Point, GroupPolygonIntersectionPolicy<Point>>;

}
