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
     * USD の points、FBX の control points に相当します。
     */
    using MeshPointId = MeshElementId<MeshPointTag>;

    /**
     * ポリゴンの角を表す要素です。
     *
     * USD の faceVertex に相当します。同じ point を複数の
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
     * polygon の平滑化指定がどう与えられたかを表します。
     *
     * smoothingGroup の値 0 は「情報なし」と「明示的なハードエッジ」の両方になり得るため、
     * どちらであるかをこの enum で区別します。インポータは元データに指定が無ければ
     * Unspecified を、指定が値 0 なら Hard を設定します。
     */
    enum class MeshSmoothingMode : uint8_t
    {
        /** 元データに平滑化情報が無い。法線生成は面法線の角度しきい値で判定します。 */
        Unspecified,
        /** 明示的なハードエッジ指定。隣接 polygon とは平滑化しません。 */
        Hard,
        /** smoothingGroup をビットマスクとして解釈します。 */
        GroupMask
    };

    /**
     * ジオメトリから faceVertex 法線を作るときの設定です。
     *
     * 両方の polygon が GroupMask の場合は、そのビットが重なる edge だけを平滑化します。
     * どちらかが Hard の場合は平滑化しません。それ以外(Unspecified を含む)は
     * 面法線同士の角度がしきい値以内なら平滑化します。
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
        MissingRequiredAttribute,
        /** point 位置に NaN/Inf が含まれている。 */
        NonFinitePosition,
        /** 属性チャンネルの論理サイズが要素数と一致しない。 */
        AttributeSizeMismatch,
        /** 自己交差などで earcut が完走しない polygon(三角形化は fan にフォールバックする)。 */
        NonSimplePolygon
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
