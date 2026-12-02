#pragma once

#include <Functions/geometryConverters.h>

#include <IO/ReadHelpers.h>
#include <IO/WriteHelpers.h>

#include <bit>
#include <cmath>

namespace DB
{

namespace ErrorCodes
{
extern const int INCORRECT_DATA;
}

/// Binary serialization helpers for the aggregate states of the geo aggregate functions.
///
/// The layout is a sequence of counts (varUInt64) followed by little-endian IEEE-754 doubles. It replaces
/// the WKT text serialization of the first version. Binary is smaller and faster, and it round-trips
/// exactly because it copies the bit patterns instead of formatting them. There is no format version
/// field because the feature has no release yet.
namespace GeoBinarySerialization
{

/// Sanity bounds for untrusted counts during deserialization. The code reads a count before it allocates,
/// so a corrupt state must not cause unbounded allocation. The limits are far above any legitimate
/// geometry. A ring of 2^26 points alone occupies 1 GiB. The `MemoryTracker` enforces the real memory
/// limit. These limits turn a corrupt count into a clean exception.
inline constexpr uint64_t kMaxPolygonsInState = 1ULL << 22;
inline constexpr uint64_t kMaxPointsInRing = 1ULL << 26;

/// Points inside one ring are contiguous plain structs of two doubles, so on little-endian platforms a
/// ring serializes as one bulk copy. `groupArray` uses the same pattern for its state. The point type
/// must be trivially copyable for the bulk copy to be valid. The `static_assert` inside `writeRingBinary`
/// enforces this at instantiation.
template <typename Point>
void writeRingBinary(const std::vector<Point, AllocatorWithMemoryTracking<Point>> & ring, WriteBuffer & buf)
{
    static_assert(
        std::is_trivially_copyable_v<Point> && std::is_standard_layout_v<Point>,
        "Bulk serialization of rings requires the point type to be a plain struct of coordinates");

    writeVarUInt(ring.size(), buf);
    if constexpr (std::endian::native == std::endian::little)
    {
        buf.write(reinterpret_cast<const char *>(ring.data()), ring.size() * sizeof(Point));
    }
    else
    {
        for (const auto & point : ring)
        {
            writeBinaryLittleEndian(boost::geometry::get<0>(point), buf);
            writeBinaryLittleEndian(boost::geometry::get<1>(point), buf);
        }
    }
}

template <typename Point>
void writeMultiPolygonBinary(const MultiPolygon<Point> & mpoly, WriteBuffer & buf)
{
    writeVarUInt(mpoly.size(), buf);
    for (const auto & poly : mpoly)
    {
        writeRingBinary(poly.outer(), buf);

        const auto & inners = poly.inners();
        writeVarUInt(inners.size(), buf);
        for (const auto & inner : inners)
            writeRingBinary(inner, buf);
    }
}

template <typename Point>
void readRingBinary(std::vector<Point, AllocatorWithMemoryTracking<Point>> & ring, size_t expected_size, ReadBuffer & buf, const char * function_name)
{
    if (expected_size > kMaxPointsInRing)
        throw Exception(
            ErrorCodes::INCORRECT_DATA,
            "Cannot deserialize the state of aggregate function {}: ring size {} exceeds the limit {}",
            function_name,
            expected_size,
            kMaxPointsInRing);

    ring.resize(expected_size);
    if constexpr (std::endian::native == std::endian::little)
    {
        buf.readStrict(reinterpret_cast<char *>(ring.data()), expected_size * sizeof(Point));
    }
    else
    {
        for (size_t i = 0; i < expected_size; ++i)
        {
            typename Point::coordinate_type x;
            typename Point::coordinate_type y;
            readBinaryLittleEndian(x, buf);
            readBinaryLittleEndian(y, buf);
            ring[i] = Point(x, y);
        }
    }

    /// States can be crafted in SQL (`unhex` into a `-State` input), so the bytes are untrusted. NaN and
    /// infinite coordinates break the preconditions of the Boost.Geometry overlay and hull algorithms.
    /// Reject them here because no validation runs between deserialization and the next overlay.
    for (const auto & point : ring)
    {
        const auto x = boost::geometry::get<0>(point);
        const auto y = boost::geometry::get<1>(point);
        if (!std::isfinite(x) || !std::isfinite(y))
            throw Exception(
                ErrorCodes::INCORRECT_DATA,
                "Cannot deserialize the state of aggregate function {}: point coordinates must be finite",
                function_name);
    }
}

template <typename Point>
void readMultiPolygonBinary(MultiPolygon<Point> & mpoly, ReadBuffer & buf, const char * function_name)
{
    uint64_t num_polygons;
    readVarUInt(num_polygons, buf);
    if (num_polygons > kMaxPolygonsInState)
        throw Exception(
            ErrorCodes::INCORRECT_DATA,
            "Cannot deserialize the state of aggregate function {}: polygon count {} exceeds the limit {}",
            function_name,
            num_polygons,
            kMaxPolygonsInState);

    mpoly.clear();
    /// No reserve of `num_polygons` here. The count comes from untrusted bytes, and a reserve would
    /// multiply a small input into a large allocation before validation of one polygon. Natural growth
    /// of the vector bounds the allocation to the bytes actually read.
    for (uint64_t p = 0; p < num_polygons; ++p)
    {
        uint64_t outer_size;
        readVarUInt(outer_size, buf);

        Polygon<Point> poly;
        readRingBinary(poly.outer(), outer_size, buf, function_name);

        uint64_t num_inners;
        readVarUInt(num_inners, buf);
        if (num_inners > kMaxPolygonsInState)
            throw Exception(
                ErrorCodes::INCORRECT_DATA,
                "Cannot deserialize the state of aggregate function {}: hole count {} exceeds the limit {}",
                function_name,
                num_inners,
                kMaxPolygonsInState);

        /// Grow the holes one at a time, for the same reason as the polygon loop above.
        for (uint64_t h = 0; h < num_inners; ++h)
        {
            uint64_t inner_size;
            readVarUInt(inner_size, buf);
            poly.inners().emplace_back();
            readRingBinary(poly.inners().back(), inner_size, buf, function_name);
        }

        mpoly.emplace_back(std::move(poly));
    }
}

}

}
