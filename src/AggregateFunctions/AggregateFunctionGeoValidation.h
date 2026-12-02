#pragma once

#include <Functions/geometryConverters.h>

#include <Common/Exception.h>

#include <cmath>

namespace DB
{

namespace ErrorCodes
{
extern const int ILLEGAL_TYPE_OF_ARGUMENT;
}

/// Rejects NaN and infinite coordinates in an input geometry. The overlay and hull algorithms of Boost.Geometry
/// have no defined behavior for such coordinates and return silently wrong results. The error code and messages
/// match `ColumnToPointsConverter`. The check runs once per input row at extraction time. Deserialized states
/// are validated inside `readRingBinary` instead, because they are untrusted bytes and no extraction runs for them.
template <typename Geometry>
void checkCoordinatesAreFinite(const Geometry & geometry)
{
    boost::geometry::for_each_point(
        geometry,
        [](const auto & point)
        {
            const auto x = boost::geometry::get<0>(point);
            const auto y = boost::geometry::get<1>(point);

            if (std::isnan(x) || std::isnan(y))
                throw Exception(ErrorCodes::ILLEGAL_TYPE_OF_ARGUMENT, "Point's component must not be NaN");

            if (std::isinf(x) || std::isinf(y))
                throw Exception(ErrorCodes::ILLEGAL_TYPE_OF_ARGUMENT, "Point's component must not be infinite");
        });
}

}
