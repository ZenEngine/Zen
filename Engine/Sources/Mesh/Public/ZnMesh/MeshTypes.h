#pragma once

#include <ZnCore/CoreTypes.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <limits>

namespace zen
{
    /** メッシュ要素 ID やインポート元インデックスで使う無効値です。 */
    inline constexpr uint32_t kInvalidMeshElementIndex = (std::numeric_limits<uint32_t>::max)();

    /** faceVertex に保持できる UV チャンネル数の上限です。 */
    inline constexpr uint32_t kMaxMeshTexCoordChannels = 8;

    /** faceVertex に保持できる頂点カラー チャンネル数の上限です。 */
    inline constexpr uint32_t kMaxMeshColorChannels = 4;

    /**
     * MeshDescriptor 内のメッシュ要素を指す、型付き ID です。
     *
     * 値は対応する内部配列へのインデックスです。タグが異なる ID は相互に変換できないため、
     * point ID を faceVertex ID として誤って渡すようなミスをコンパイル時に避けられます。
     */
    template<typename Tag>
    class MeshElementId final
    {
    public:
        using ValueType = uint32_t;

        constexpr MeshElementId() noexcept = default;

        /** 検証済みの要素インデックスから ID を作成します。 */
        explicit constexpr MeshElementId(uint32_t value) noexcept
            : _value{ value }
        {
        }

        /** この要素型の無効 ID を返します。 */
        [[nodiscard]] static constexpr MeshElementId Invalid() noexcept { return MeshElementId{}; }

        /** 実在する要素を指している場合に true を返します。 */
        [[nodiscard]] constexpr bool IsValid() const noexcept { return _value != kInvalidMeshElementIndex; }

        /** 生の要素インデックスを返します。 */
        [[nodiscard]] constexpr uint32_t GetValue() const noexcept { return _value; }

        /** IsValid() と同じ意味で使える bool 変換です。 */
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

    /**
     * 共有される位置要素です。
     *
     * USD の points、FBX の control points、UE の Vertex に相当します。
     */
    using MeshPointId = MeshElementId<MeshPointTag>;

    /**
     * ポリゴンの角を表す要素です。
     *
     * USD の faceVertex、UE の VertexInstance に相当します。同じ point を複数の
     * polygon が共有していても、法線、タンジェント、UV、カラーは角ごとに異なるため、
     * それらの属性はここに持たせます。
     */
    using MeshFaceVertexId = MeshElementId<MeshFaceVertexTag>;

    /** 2 つの point の間にある無向エッジです。 */
    using MeshEdgeId = MeshElementId<MeshEdgeTag>;

    /** 3 つ以上の faceVertex で構成される polygon 要素です。 */
    using MeshPolygonId = MeshElementId<MeshPolygonTag>;

    /** polygon に割り当てる material または section のグループです。 */
    using MeshPolygonGroupId = MeshElementId<MeshPolygonGroupTag>;

    /** faceVertex に保持する 2D テクスチャ座標です。 */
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

    /** polygon を三角形化するときに要求する頂点順です。 */
    enum class MeshWindingOrder : uint8_t
    {
        CounterClockwise,
        Clockwise
    };

    /**
     * ジオメトリから faceVertex 法線を作るときの設定です。
     *
     * smoothingGroup が両方の polygon に設定されている場合は、そのビットが重なる edge だけを平滑化します。
     * どちらか片方でも 0 の場合は、面法線同士の角度がしきい値以内なら平滑化します。
     */
    struct MeshNormalGenerationOptions final
    {
        float creaseAngleThresholdRadians{ 0.5235987756f };
        bool useSmoothingGroups{ true };
    };

    /** 検証結果の重要度です。 */
    enum class MeshValidationSeverity : uint8_t
    {
        Warning,
        Error
    };

    /** 検証エラーや警告を分類する安定したコードです。 */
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

    /** MeshDescriptor::Validate() が返す検証結果の 1 件です。 */
    struct MeshValidationIssue final
    {
        MeshValidationSeverity severity{ MeshValidationSeverity::Error };
        MeshValidationCode code{ MeshValidationCode::InvalidPolygon };
        uint32_t elementIndex{ kInvalidMeshElementIndex };
        String message{};
    };

    /** インポータやランタイムの要求に合わせて検証内容を切り替える設定です。 */
    struct MeshValidationOptions final
    {
        bool warnDegeneratePolygons{ true };
        bool requireFaceVertexNormals{ false };
        bool requireTexCoord0{ false };
    };
}
