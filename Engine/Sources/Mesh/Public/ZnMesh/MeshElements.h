#pragma once

#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnCore/Strings/String.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace zen
{
    /** point に付随する属性チャンネル群です。 */
    struct MeshPointAttributes final
    {
        /** すべての point 属性チャンネルを消去します。 */
        void Clear();

        /** 値を作らずに point 属性チャンネルの容量を予約します。 */
        void Reserve(size_t pointCapacity);

        /** point 数に合わせて、すべての point 属性チャンネルの論理サイズを変更します。 */
        void Resize(size_t pointCount);

        /** すべての point 属性チャンネルに未設定のスロットを 1 つ追加します。 */
        void PushPoint();

        /** インポート元アセットの control-point/index を必要な場合だけ保持します。 */
        MeshAttributeChannel<uint32_t> sourceIndices{};
    };

    /** faceVertex に付随する属性チャンネル群です。 */
    struct MeshFaceVertexAttributes final
    {
        /** すべての faceVertex 属性チャンネルを消去します。 */
        void Clear();

        /** 値を作らずに faceVertex 属性チャンネルの容量を予約します。 */
        void Reserve(size_t faceVertexCapacity);

        /** faceVertex 数に合わせて、すべての faceVertex 属性チャンネルの論理サイズを変更します。 */
        void Resize(size_t faceVertexCount);

        /** すべての faceVertex 属性チャンネルに未設定のスロットを 1 つ追加します。 */
        void PushFaceVertex();

        MeshAttributeChannel<Vector3f> normals{};
        MeshAttributeChannel<Vector3f> tangents{};
        MeshAttributeChannel<Vector3f> bitangents{};
        std::array<MeshAttributeChannel<MeshTexCoord2f>, kMaxMeshTexCoordChannels> texCoords{};
        std::array<MeshAttributeChannel<LinearColor>, kMaxMeshColorChannels> colors{};
    };

    /**
     * 連続した faceVertex 範囲で表現される polygon です。
     *
     * polygon 自身は point ID を直接持ちません。point ID が必要な場合は
     * MeshDescriptor::GetPolygonFaceVertexPoints() を使います。
     */
    struct MeshPolygon final
    {
        MeshFaceVertexId firstFaceVertex{};
        uint32_t faceVertexCount{};
        MeshPolygonGroupId polygonGroup{};
        uint32_t smoothingGroup{};
        /** smoothingGroup の解釈(欠落と明示的ハードエッジの区別)。 */
        MeshSmoothingMode smoothingMode{ MeshSmoothingMode::Unspecified };
    };

    /**
     * 2 つの point を結ぶ無向エッジです。
     *
     * 接続している faceVertex は MeshDescriptor::GetEdgeFaceVertices()、
     * 接続している polygon は MeshDescriptor::GetEdgePolygons() で取得できます。
     */
    struct MeshEdge final
    {
        MeshPointId point0{};
        MeshPointId point1{};
    };

    /** MeshDescriptor 内部でエッジの接続情報を管理する並列配列エントリです。 */
    struct MeshEdgeConnectivity final
    {
        uint32_t firstFaceVertex{};
        uint32_t faceVertexCount{};
        uint32_t firstPolygon{};
        uint32_t polygonCount{};
    };

    /** MeshDescriptor 内部で point の接続情報を管理する並列配列エントリです。 */
    struct MeshPointConnectivity final
    {
        uint32_t firstConnectedFaceVertex{};
        uint32_t connectedFaceVertexCount{};
    };

    /**
     * 3 つの faceVertex ID で表現される三角形です。
     *
     * 三角形インデックスを faceVertex 空間で持つことで、分割法線や UV seam のような
     * 角ごとの属性を失わずに扱えます。
     */
    struct MeshTriangle final
    {
        MeshFaceVertexId faceVertex0{};
        MeshFaceVertexId faceVertex1{};
        MeshFaceVertexId faceVertex2{};

        /**
         * この三角形の分割元 polygon です。
         *
         * 三角形化結果を消費する側(index buffer/接線生成/collision/meshlet)が
         * polygon 単位の情報(group/smoothing)へ戻れるようにします。
         */
        MeshPolygonId sourcePolygon{};
    };

    /** 名前付きの polygon group です。通常はインポート元の material slot に対応します。 */
    struct MeshPolygonGroup final
    {
        String name{};
        uint32_t importedMaterialIndex{ kInvalidMeshElementIndex };
    };
}
