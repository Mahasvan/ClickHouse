#pragma once

#include <AggregateFunctions/AggregateFunctionGeoBinarySerialization.h>
#include <AggregateFunctions/AggregateFunctionGeoValidation.h>
#include <AggregateFunctions/IAggregateFunction.h>

#include <Columns/ColumnArray.h>
#include <Columns/ColumnTuple.h>
#include <Columns/ColumnsNumber.h>

#include <DataTypes/DataTypeArray.h>
#include <DataTypes/DataTypeFactory.h>
#include <DataTypes/DataTypeTuple.h>
#include <DataTypes/DataTypesNumber.h>

#include <IO/ReadHelpers.h>
#include <IO/WriteHelpers.h>

#include <Functions/geometry.h>
#include <Functions/geometryConverters.h>

#include <Common/VectorWithMemoryTracking.h>

#include <boost/geometry.hpp>
#include <boost/geometry/geometries/point_xy.hpp>

#include <algorithm>
#include <bit>
#include <optional>

namespace DB
{

namespace ErrorCodes
{
extern const int BAD_ARGUMENTS;
extern const int INCORRECT_DATA;
}

template <typename Point>
struct AggregateFunctionGroupPolygonData
{
    MultiPolygon<Point> accumulated;
    /// Input geometries not yet folded into `accumulated`. The union policy buffers inputs here and folds
    /// them in divide-and-conquer order once the buffer fills. Incremental one-by-one union is quadratic
    /// in the size of the running union, and a balanced pairwise tree is not. PostGIS `ST_Union` uses
    /// cascaded union for the same reason. The intersection policy never uses the buffer. Intersection
    /// shrinks monotonically, so batching cannot help.
    VectorWithMemoryTracking<MultiPolygon<Point>> pending;
    bool has_value = false;
};

template <typename Point, typename Policy>
class AggregateFunctionGroupPolygonOp final
    : public IAggregateFunctionDataHelper<AggregateFunctionGroupPolygonData<Point>, AggregateFunctionGroupPolygonOp<Point, Policy>>
{
private:
    using Data = AggregateFunctionGroupPolygonData<Point>;
    GeometryColumnType input_type;
    bool correct_geometry = true;

    /// The custom geo type name (e.g. `LineString`) takes precedence. A type without a custom name
    /// (e.g. a computed `Array(Tuple(Float64, Float64))`) is resolved structurally, as for the
    /// other geo functions. Named non-areal types (`Point`, `LineString`, `MultiLineString`, `MultiPoint`)
    /// share the storage layout with areal ones but must not be reinterpreted as polygons.
    static GeometryColumnType resolveInputType(const DataTypePtr & type)
    {
        auto geometry_type = getGeometryColumnTypeFromDataType(type);
        if (geometry_type
            && (*geometry_type == GeometryColumnType::Ring || *geometry_type == GeometryColumnType::Polygon
                || *geometry_type == GeometryColumnType::MultiPolygon))
            return *geometry_type;

        throw Exception(
            ErrorCodes::BAD_ARGUMENTS,
            "Unsupported geometry type for {}: {}. Expected Ring, Polygon, or MultiPolygon",
            Policy::name,
            type->getName());
    }

    static std::optional<MultiPolygon<Point>> extractMultiPolygon(const Field & field, GeometryColumnType type, bool should_correct)
    {
        MultiPolygon<Point> result;
        switch (type)
        {
            case GeometryColumnType::Ring: {
                auto ring = getRingFromField<Point>(field);
                checkCoordinatesAreFinite(ring);
                if (ring.empty())
                    return std::nullopt;
                Polygon<Point> polygon;
                polygon.outer() = std::move(ring);
                if (should_correct)
                    boost::geometry::correct(polygon);
                result.emplace_back(std::move(polygon));
                break;
            }
            case GeometryColumnType::Polygon: {
                auto polygon = getPolygonFromField<Point>(field);
                checkCoordinatesAreFinite(polygon);
                if (polygon.outer().empty())
                    return std::nullopt;
                if (should_correct)
                    boost::geometry::correct(polygon);
                result.emplace_back(std::move(polygon));
                break;
            }
            case GeometryColumnType::MultiPolygon: {
                result = getMultiPolygonFromField<Point>(field);
                checkCoordinatesAreFinite(result);
                if (result.empty())
                    return std::nullopt;
                if (should_correct)
                    boost::geometry::correct(result);
                break;
            }
            default: UNREACHABLE();
        }
        return result;
    }

public:
    explicit AggregateFunctionGroupPolygonOp(const DataTypes & argument_types_, bool correct_geometry_ = true)
        : IAggregateFunctionDataHelper<Data, AggregateFunctionGroupPolygonOp<Point, Policy>>(
              argument_types_, {}, DataTypeFactory::instance().get("MultiPolygon"))
        , input_type(resolveInputType(argument_types_.at(0)))
        , correct_geometry(correct_geometry_)
    {
    }

    [[nodiscard]] String getName() const override { return Policy::name; }

    [[nodiscard]] bool allocatesMemoryInArena() const override { return false; }

    /// Number of buffered input geometries that triggers a divide-and-conquer fold. Sedona uses 1000 for
    /// the same algorithm. ClickHouse states cross the network in distributed aggregation, so a smaller
    /// buffer keeps serialized states small.
    static constexpr size_t kUnionBufferSize = 256;

    /// Folds the pending buffer into one multipolygon in divide-and-conquer order and merges the result
    /// into `accumulated`. Union is associative, so the tree order changes only rounding noise, never the
    /// semantics. The overlay cost at each tree level stays proportional to the total input size. This
    /// avoids the quadratic cost of folding one input at a time into a growing union. PostGIS `ST_Union`
    /// uses cascaded union (GEOS `UnaryUnionOp`) for the same reason.
    static void flushPending(Data & state)
    {
        /// A throw inside the fold fails the query and destroys the state, so the moved-from entries
        /// in `pending` need no rollback. All moved-from multipolygons destruct correctly.
        if (state.pending.empty())
            return;

        /// Orders the inputs by the x-coordinate of the envelope center, so neighbors in the tree are
        /// spatially close and their unions stay small. GEOS uses an STRtree for the same effect. The
        /// ordering changes only rounding noise, never the semantics.
        VectorWithMemoryTracking<std::pair<Float64, size_t>> order;
        order.reserve(state.pending.size());
        for (size_t i = 0; i < state.pending.size(); ++i)
        {
            boost::geometry::model::box<Point> box;
            boost::geometry::envelope(state.pending[i], box);
            order.emplace_back(boost::geometry::get<boost::geometry::min_corner, 0>(box) + boost::geometry::get<boost::geometry::max_corner, 0>(box), i);
        }
        std::stable_sort(order.begin(), order.end(), [](const auto & lhs, const auto & rhs) { return lhs.first < rhs.first; });

        VectorWithMemoryTracking<MultiPolygon<Point>> work;
        work.reserve(order.size());
        for (const auto & [key, index] : order)
            work.emplace_back(std::move(state.pending[index]));
        state.pending.clear();

        while (work.size() > 1)
        {
            VectorWithMemoryTracking<MultiPolygon<Point>> next;
            next.reserve((work.size() + 1) / 2);
            for (size_t i = 0; i < work.size(); i += 2)
            {
                if (i + 1 < work.size())
                {
                    MultiPolygon<Point> combined;
                    Policy::combine(work[i], work[i + 1], combined);
                    next.emplace_back(std::move(combined));
                }
                else
                {
                    next.emplace_back(std::move(work[i]));
                }
            }
            work = std::move(next);
        }

        if (!state.has_value)
        {
            state.accumulated = std::move(work[0]);
            state.has_value = true;
        }
        else
        {
            MultiPolygon<Point> combined;
            Policy::combine(state.accumulated, work[0], combined);
            state.accumulated = std::move(combined);
        }
    }

    void add(AggregateDataPtr __restrict place, const IColumn ** columns, size_t row_num, Arena *) const override
    {
        auto & state = this->data(place);

        if (state.has_value && Policy::canSkipAdd(state.accumulated))
            return;

        bool should_correct = correct_geometry;
        if (this->argument_types.size() == 2)
        {
            const auto & col = assert_cast<const ColumnUInt8 &>(*columns[1]);
            should_correct = col.getData()[row_num] != 0;
        }

        Field field;
        columns[0]->get(row_num, field);
        auto current = extractMultiPolygon(field, input_type, should_correct);
        if (!current)
            return;

        if constexpr (Policy::uses_buffer)
        {
            state.pending.emplace_back(std::move(*current));
            if (state.pending.size() >= kUnionBufferSize)
                flushPending(state);
        }
        else
        {
            if (!state.has_value)
            {
                state.accumulated = std::move(*current);
                state.has_value = true;
            }
            else
            {
                MultiPolygon<Point> combined;
                Policy::combine(state.accumulated, *current, combined);
                state.accumulated = std::move(combined);
            }
        }
    }

    void mergeImpl(AggregateDataPtr __restrict place, ConstAggregateDataPtr rhs, Arena *) const override
    {
        auto & state = this->data(place);
        const auto & rhs_state = this->data(rhs);

        if (!rhs_state.has_value && rhs_state.pending.empty())
            return;

        if constexpr (Policy::uses_buffer)
        {
            /// The accumulated geometry of `rhs` joins the buffer as one input. The merge then folds all
            /// operands in one balanced tree instead of one union per merged state. Union is associative
            /// and commutative, so the operand order cannot change the result.
            for (const auto & mp : rhs_state.pending)
                state.pending.emplace_back(mp);
            if (rhs_state.has_value)
                state.pending.emplace_back(rhs_state.accumulated);

            if (state.pending.size() >= kUnionBufferSize)
                flushPending(state);
        }
        else
        {
            if (!rhs_state.has_value)
                return;

            if (!state.has_value)
            {
                state.accumulated = rhs_state.accumulated;
                state.has_value = true;
            }
            else
            {
                if (Policy::tryShortCircuitMerge(state.accumulated, rhs_state.accumulated))
                    return;

                MultiPolygon<Point> combined;
                Policy::combine(state.accumulated, rhs_state.accumulated, combined);
                state.accumulated = std::move(combined);
            }
        }
    }

    void serialize(ConstAggregateDataPtr __restrict place, WriteBuffer & buf, std::optional<size_t> /* version */) const override
    {
        /// The state must not change here. `serialize` can run concurrently on a shared state.
        /// The pending buffer travels as separate geometries, so no folding is needed.
        const auto & state = this->data(place);

        writeBinaryLittleEndian(state.has_value, buf);
        if (state.has_value)
            GeoBinarySerialization::writeMultiPolygonBinary(state.accumulated, buf);

        writeVarUInt(state.pending.size(), buf);
        for (const auto & mp : state.pending)
            GeoBinarySerialization::writeMultiPolygonBinary(mp, buf);
    }

    void deserialize(AggregateDataPtr __restrict place, ReadBuffer & buf, std::optional<size_t> /* version */, Arena *) const override
    {
        auto & state = this->data(place);

        const String function_name = getName();

        readBinaryLittleEndian(state.has_value, buf);
        if (state.has_value)
            GeoBinarySerialization::readMultiPolygonBinary(state.accumulated, buf, function_name.data());

        uint64_t pending_count;
        readVarUInt(pending_count, buf);
        /// Invariant of `add` and `mergeImpl`: the buffer flushes as soon as it reaches the limit, so a
        /// serialized state never carries more than `kUnionBufferSize - 1` pending geometries. Twice the
        /// limit is the corruption bound — generous but bounded.
        if (pending_count > kUnionBufferSize * 2)
            throw Exception(
                ErrorCodes::INCORRECT_DATA,
                "Cannot deserialize the state of aggregate function {}: pending count {} exceeds the limit {}",
                function_name,
                pending_count,
                kUnionBufferSize * 2);

        if constexpr (!Policy::uses_buffer)
        {
            /// Intersection never buffers inputs. A nonzero pending count means a crafted state.
            if (pending_count != 0)
                throw Exception(
                    ErrorCodes::INCORRECT_DATA,
                    "Cannot deserialize the state of aggregate function {}: pending count {} in a state that never buffers",
                    function_name,
                    pending_count);
        }

        state.pending.clear();
        /// No reserve of `pending_count` here either — same reason as in `readMultiPolygonBinary`.
        for (uint64_t i = 0; i < pending_count; ++i)
        {
            MultiPolygon<Point> mp;
            GeoBinarySerialization::readMultiPolygonBinary(mp, buf, function_name.data());
            state.pending.emplace_back(std::move(mp));
        }
    }

    void insertResultInto(AggregateDataPtr __restrict place, IColumn & to, Arena *) const override
    {
        auto & state = this->data(place);

        auto & column_array = assert_cast<ColumnArray &>(to);

        /// Buffered inputs are part of the logical state and must join the result. Mutation of the state
        /// is safe here — aggregation for this group is complete.
        if constexpr (Policy::uses_buffer)
            flushPending(state);

        if (!state.has_value)
        {
            column_array.insertDefault();
            return;
        }

        MultiPolygonSerializer<Point> serializer;
        serializer.add(state.accumulated);
        auto result_column = serializer.finalize();

        column_array.insertFrom(*result_column, 0);
    }
};

}
