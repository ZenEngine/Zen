#pragma once

#include <ZnCore/CoreTypes.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <limits>
#include <string>

namespace zen
{
    inline constexpr uint32_t kInvalidMeshElementIndex = (std::numeric_limits<uint32_t>::max)();
    inline constexpr uint32_t kMaxMeshTexCoordChannels = 8;
    inline constexpr uint32_t kMaxMeshColorChannels = 4;

    template<typename Tag>
    class MeshElementId final
    {
    public:
        using ValueType = uint32_t;

        constexpr MeshElementId() noexcept = default;

        explicit constexpr MeshElementId(uint32_t value) noexcept
            : _value{ value }
        {
        }

        [[nodiscard]] static constexpr MeshElementId Invalid() noexcept { return MeshElementId{}; }
        [[nodiscard]] constexpr bool IsValid() const noexcept { return _value != kInvalidMeshElementIndex; }
        [[nodiscard]] constexpr uint32_t GetValue() const noexcept { return _value; }
        explicit constexpr operator bool() const noexcept { return IsValid(); }

        [[nodiscard]] friend constexpr bool operator==(MeshElementId lhs, MeshElementId rhs) noexcept
        {
            return lhs._value == rhs._value;
        }

        [[nodiscard]] friend constexpr bool operator!=(MeshElementId lhs, MeshElementId rhs) noexcept
        {
            return lhs._value != rhs._value;
        }

    private:
        uint32_t _value{ kInvalidMeshElementIndex };
    };

    struct MeshPointTag final {};
    struct MeshFaceVertexTag final {};
    struct MeshEdgeTag final {};
    struct MeshPolygonTag final {};
    struct MeshPolygonGroupTag final {};

    using MeshPointId = MeshElementId<MeshPointTag>;
    using MeshFaceVertexId = MeshElementId<MeshFaceVertexTag>;
    using MeshEdgeId = MeshElementId<MeshEdgeTag>;
    using MeshPolygonId = MeshElementId<MeshPolygonTag>;
    using MeshPolygonGroupId = MeshElementId<MeshPolygonGroupTag>;

    struct MeshTexCoord2f final
    {
        constexpr MeshTexCoord2f() noexcept = default;

        constexpr MeshTexCoord2f(float inU, float inV) noexcept
            : u{ inU }
            , v{ inV }
        {
        }

        float u{};
        float v{};
    };

    enum class MeshWindingOrder : uint8_t
    {
        CounterClockwise,
        Clockwise
    };

    enum class MeshValidationSeverity : uint8_t
    {
        Warning,
        Error
    };

    enum class MeshValidationCode : uint8_t
    {
        InvalidPoint,
        InvalidFaceVertex,
        InvalidPolygon,
        InvalidPolygonGroup,
        PolygonTooSmall,
        DegeneratePolygon,
        InvalidEdge,
        InvalidConnectivity,
        MissingRequiredAttribute
    };

    struct MeshValidationIssue final
    {
        MeshValidationSeverity severity{ MeshValidationSeverity::Error };
        MeshValidationCode code{ MeshValidationCode::InvalidPolygon };
        uint32_t elementIndex{ kInvalidMeshElementIndex };
        std::string message{};
    };

    struct MeshValidationOptions final
    {
        bool warnDegeneratePolygons{ true };
        bool requireFaceVertexNormals{ false };
        bool requireTexCoord0{ false };
    };
}
