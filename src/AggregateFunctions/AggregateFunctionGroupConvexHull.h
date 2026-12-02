#pragma once

#include <AggregateFunctions/AggregateFunctionGeoBinarySerialization.h>
#include <AggregateFunctions/AggregateFunctionGeoValidation.h>
#include <AggregateFunctions/IAggregateFunction.h>

#include <Columns/ColumnArray.h>
#include <Columns/ColumnConst.h>
#include <Columns/ColumnTuple.h>
#include <Columns/ColumnVariant.h>
#include <Columns/ColumnsNumber.h>

#include <DataTypes/DataTypeArray.h>
#include <DataTypes/DataTypeFactory.h>
#include <DataTypes/DataTypeTuple.h>
#include <DataTypes/DataTypeVariant.h>
#include <DataTypes/DataTypesNumber.h>

#include <IO/ReadHelpers.h>
#include <IO/WriteHelpers.h>

#include <Functions/geometry.h>
#include <Functions/geometryConverters.h>

#include <boost/geometry.hpp>
#include <boost/geometry/geometries/point_xy.hpp>

#include <optional>

namespace DB
{

namespace ErrorCodes
{
extern const int BAD_ARGUMENTS;
extern const int LOGICAL_ERROR;
extern const int INCORRECT_DATA;
}

template <typename Point>
struct AggregateFunctionGroupConvexHullData
{
    MultiPolygon<Point> accumulated;
    bool has_value = false;
};

template <typename Point>
class AggregateFunctionGroupConvexHull final
    : public IAggregateFunctionDataHelper<AggregateFunctionGroupConvexHullData<Point>, AggregateFunctionGroupConvexHull<Point>>
{
private:
    using Data = AggregateFunctionGroupConvexHullData<Point>;
    /// `std::nullopt` means `Geometry`.
    std::optional<GeometryColumnType> input_type;
    bool correct_geometry = true;
    size_t prune_interval;

public:
    static constexpr size_t kDefaultPruneInterval = 200;

private:
    static MultiPolygon<Point> computeHull(const MultiPolygon<Point> & accumulated)
    {
        if (accumulated.empty())
            return {};

        /// Second line of defense: a hull over zero points is empty. `boost::geometry::convex_hull` over
        /// only zero-vertex ranges never assigns its extreme points and emits uninitialized coordinates.
        bool any_points = false;
        for (const auto & poly : accumulated)
        {
            if (!poly.outer().empty())
            {
                any_points = true;
                break;
            }
        }
        if (!any_points)
            return {};

        Polygon<Point> hull;
        boost::geometry::convex_hull(accumulated, hull);

        MultiPolygon<Point> result;
        result.emplace_back(std::move(hull));
        return result;
    }

    /// Replaces the accumulated polygons by their convex hull once there are too many of them.
    /// The decision uses the actual size of the accumulator, so it also works for states merged
    /// from deserialized states.
    void pruneIfNeeded(Data & state) const
    {
        if (state.accumulated.size() >= prune_interval)
            state.accumulated = computeHull(state.accumulated);
    }

    /// Returns `std::nullopt` for `Geometry`, whose rows are dispatched by their variant discriminator.
    /// The custom geo type name takes precedence. A type without a custom name (e.g. a computed
    /// `Array(Array(Tuple(Float64, Float64)))`) is resolved structurally, as for the other geo functions.
    static std::optional<GeometryColumnType> resolveInputType(const DataTypePtr & type)
    {
        if (type->getName() == "Geometry")
            return std::nullopt;

        if (auto geometry_type = getGeometryColumnTypeFromDataType(type))
            return *geometry_type;

        throw Exception(
            ErrorCodes::BAD_ARGUMENTS,
            "Unsupported geometry type for {}: {}. Expected Point, MultiPoint, Ring, Polygon, MultiPolygon, LineString, MultiLineString, "
            "or Geometry",
            "groupConvexHull",
            type->getName());
    }

public:
    explicit AggregateFunctionGroupConvexHull(
        const DataTypes & argument_types_, const Array & parameters_, bool correct_geometry_ = true, size_t prune_interval_ = kDefaultPruneInterval)
        : IAggregateFunctionDataHelper<Data, AggregateFunctionGroupConvexHull<Point>>(
              argument_types_, parameters_, DataTypeFactory::instance().get("Ring"))
        , input_type(resolveInputType(argument_types_.at(0)))
        , correct_geometry(correct_geometry_)
        , prune_interval(prune_interval_)
    {
    }

    [[nodiscard]] String getName() const override { return "groupConvexHull"; }

    [[nodiscard]] bool allocatesMemoryInArena() const override { return false; }

    /// `prune_interval` only controls when interior points are pruned to bound memory. Pruning is exact
    /// (`conv(A ∪ B) = conv(conv(A) ∪ conv(B))`), so the parameter cannot change the result, and it is not
    /// part of the serialized state. States built with different intervals are merge-compatible, the same
    /// way `count` treats its states regardless of how they were produced.
    /// Warning: this comparison uses only the name and the argument types. A future parameter that
    /// changes the state layout must join the comparison.
    [[nodiscard]] bool haveSameStateRepresentationImpl(const IAggregateFunction & rhs) const override
    {
        return this->getName() == rhs.getName() && this->haveEqualArgumentTypes(rhs);
    }

    /// Accumulation helpers — shared by the main switch and the Geometry variant switch.
    static void accumulatePoint(Data & state, Point && point, bool should_correct)
    {
        checkCoordinatesAreFinite(point);
        Polygon<Point> polygon;
        polygon.outer().push_back(std::move(point));
        if (should_correct)
            boost::geometry::correct(polygon);
        state.accumulated.emplace_back(std::move(polygon));
        state.has_value = true;
    }

    static void accumulateMultiPoint(Data & state, MultiPoint<Point> && multipoint, bool should_correct)
    {
        checkCoordinatesAreFinite(multipoint);
        if (multipoint.empty())
            return;
        Polygon<Point> polygon;
        polygon.outer().assign(multipoint.begin(), multipoint.end());
        if (should_correct)
            boost::geometry::correct(polygon);
        state.accumulated.emplace_back(std::move(polygon));
        state.has_value = true;
    }

    static void accumulateRing(Data & state, Ring<Point> && ring, bool should_correct)
    {
        checkCoordinatesAreFinite(ring);
        /// Empty inputs contribute no points. Skipping them keeps zero-vertex shells out of the accumulator.
        /// `boost::geometry::convex_hull` over only zero-vertex ranges never assigns its extreme points,
        /// and the output ring would contain uninitialized coordinates.
        if (ring.empty())
            return;
        Polygon<Point> polygon;
        polygon.outer() = std::move(ring);
        if (should_correct)
            boost::geometry::correct(polygon);
        state.accumulated.emplace_back(std::move(polygon));
        state.has_value = true;
    }

    static void accumulatePolygon(Data & state, Polygon<Point> && poly, bool should_correct)
    {
        checkCoordinatesAreFinite(poly);
        if (poly.outer().empty())
            return;
        /// Hole vertices lie inside the outer ring, so they cannot affect the hull.
        poly.inners().clear();
        if (should_correct)
            boost::geometry::correct(poly);
        state.accumulated.emplace_back(std::move(poly));
        state.has_value = true;
    }

    static void accumulateMultiPolygon(Data & state, MultiPolygon<Point> && mpoly, bool should_correct)
    {
        checkCoordinatesAreFinite(mpoly);
        for (auto & poly : mpoly)
        {
            if (poly.outer().empty())
                continue;
            poly.inners().clear();
            if (should_correct)
                boost::geometry::correct(poly);
            state.accumulated.emplace_back(std::move(poly));
            state.has_value = true;
        }
    }

    static void accumulateLineString(Data & state, LineString<Point> && ls, bool should_correct)
    {
        checkCoordinatesAreFinite(ls);
        if (ls.empty())
            return;
        Polygon<Point> polygon;
        polygon.outer().assign(ls.begin(), ls.end());
        if (should_correct)
            boost::geometry::correct(polygon);
        state.accumulated.emplace_back(std::move(polygon));
        state.has_value = true;
    }

    static void accumulateMultiLineString(Data & state, MultiLineString<Point> && mls, bool should_correct)
    {
        checkCoordinatesAreFinite(mls);
        for (auto & ls : mls)
        {
            if (ls.empty())
                continue;
            Polygon<Point> polygon;
            polygon.outer().assign(ls.begin(), ls.end());
            if (should_correct)
                boost::geometry::correct(polygon);
            state.accumulated.emplace_back(std::move(polygon));
            state.has_value = true;
        }
    }

    void add(AggregateDataPtr __restrict place, const IColumn ** columns, size_t row_num, Arena *) const override
    {
        auto & state = this->data(place);

        /// If the second argument is provided and is 0, skip geometry correction for this row.
        bool should_correct = correct_geometry;
        if (this->argument_types.size() == 2)
        {
            const auto & col = assert_cast<const ColumnUInt8 &>(*columns[1]);
            should_correct = col.getData()[row_num] != 0;
        }

        /// Extract via Field which works for any column type including ColumnConst.
        Field field;
        columns[0]->get(row_num, field);

        GeometryColumnType geometry_type = GeometryColumnType::Null;
        if (input_type)
        {
            geometry_type = *input_type;
        }
        else
        {
            /// Geometry (Variant) column: `GeometryColumnType` matches the global discriminators of `Geometry`.
            const IColumn * column = columns[0];
            size_t variant_row = row_num;
            if (const auto * column_const = typeid_cast<const ColumnConst *>(column))
            {
                column = &column_const->getDataColumn();
                variant_row = 0;
            }
            const auto & variant_col = assert_cast<const ColumnVariant &>(*column);
            auto global_discr = variant_col.globalDiscriminatorAt(variant_row);
            if (global_discr == ColumnVariant::NULL_DISCRIMINATOR)
                return; /// NULL row, skip
            geometry_type = static_cast<GeometryColumnType>(global_discr);
        }

        switch (geometry_type)
        {
            case GeometryColumnType::Point: accumulatePoint(state, getPointFromField<Point>(field), should_correct); break;
            case GeometryColumnType::MultiPoint:
                accumulateMultiPoint(state, getMultiPointFromField<Point>(field), should_correct);
                break;
            case GeometryColumnType::Ring: accumulateRing(state, getRingFromField<Point>(field), should_correct); break;
            case GeometryColumnType::Polygon: accumulatePolygon(state, getPolygonFromField<Point>(field), should_correct); break;
            case GeometryColumnType::MultiPolygon:
                accumulateMultiPolygon(state, getMultiPolygonFromField<Point>(field), should_correct);
                break;
            case GeometryColumnType::Linestring:
                accumulateLineString(state, getLineStringFromField<Point>(field), should_correct);
                break;
            case GeometryColumnType::MultiLinestring:
                accumulateMultiLineString(state, getMultiLineStringFromField<Point>(field), should_correct);
                break;
            case GeometryColumnType::Null:
                throw Exception(ErrorCodes::LOGICAL_ERROR, "Unexpected geometry type in {}", getName());
        }

        /// Periodically prune interior points to bound memory.
        pruneIfNeeded(state);
    }

    void mergeImpl(AggregateDataPtr __restrict place, ConstAggregateDataPtr rhs, Arena *) const override
    {
        auto & state = this->data(place);
        const auto & rhs_state = this->data(rhs);

        if (!rhs_state.has_value)
            return;

        if (!state.has_value)
        {
            state.accumulated = rhs_state.accumulated;
            state.has_value = true;
        }
        else
        {
            /// Append all polygons from rhs into our accumulator.
            state.accumulated.insert(state.accumulated.end(), rhs_state.accumulated.begin(), rhs_state.accumulated.end());
        }

        /// Prune after merge if the combined state is large.
        pruneIfNeeded(state);
    }

    void serialize(ConstAggregateDataPtr __restrict place, WriteBuffer & buf, std::optional<size_t> /* version */) const override
    {
        /// The state must not change here. `serialize` can run concurrently on a shared state
        /// (e.g. when several queries read the same column of a `Memory` table).
        /// The hull minimizes the serialized size, so it is computed into a local geometry.
        const auto & state = this->data(place);

        writeBinaryLittleEndian(state.has_value, buf);
        if (!state.has_value)
            return;

        MultiPolygon<Point> hull = computeHull(state.accumulated);
        GeoBinarySerialization::writeMultiPolygonBinary(hull, buf);
    }

    void deserialize(AggregateDataPtr __restrict place, ReadBuffer & buf, std::optional<size_t> /* version */, Arena *) const override
    {
        auto & state = this->data(place);

        readBinaryLittleEndian(state.has_value, buf);
        if (!state.has_value)
            return;

        const String function_name = getName();
        GeoBinarySerialization::readMultiPolygonBinary(state.accumulated, buf, function_name.data());
    }

    void insertResultInto(AggregateDataPtr __restrict place, IColumn & to, Arena *) const override
    {
        auto & state = this->data(place);

        auto & column_array = assert_cast<ColumnArray &>(to);

        auto hull = computeHull(state.accumulated);
        if (hull.empty())
        {
            column_array.insertDefault();
            return;
        }

        /// The result is the outer ring of the convex hull polygon.
        const Ring<Point> & hull_ring = hull.front().outer();

        RingSerializer<Point> serializer;
        serializer.add(hull_ring);
        auto result_column = serializer.finalize();

        column_array.insertFrom(*result_column, 0);
    }
};

}
