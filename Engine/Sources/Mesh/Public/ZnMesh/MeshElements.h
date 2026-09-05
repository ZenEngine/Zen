#pragma once

#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnCore/Strings/String.h>

#include <array>
#include <cstddef>
#include <cstdint>

namespace zen
{
    /**
     * point 1 個ぶんのスキン影響の集合(オーサリング値)です。
     *
     * joints は MeshSkinJointId の値(skin-local index)、weights は正規化前の生の値です。
     * 影響数の選別・正規化・量子化は行わず、cook が描画用(上位 4・Σ=65535)へ落とします。
     * 同じ joint を複数回書くことは想定しません(インポータ側で合算してください)。
     */
    struct MeshPointSkinWeights final
    {
        uint32_t influenceCount{ 0 };
        std::array<uint16_t, kMaxMeshSkinInfluences> joints{};
        std::array<float, kMaxMeshSkinInfluences> weights{};

        /** 影響を 1 本追加します。上限に達している場合は false を返し何もしません。 */
        bool Add(MeshSkinJointId joint, float weight) noexcept
        {
            if (influenceCount >= kMaxMeshSkinInfluences)
                return false;
            joints[influenceCount] = static_cast<uint16_t>(joint.GetValue());
            weights[influenceCount] = weight;
            ++influenceCount;
            return true;
        }
    };

    /**
     * このメッシュのスキンが参照する joint 1 個(skin-local)です。
     *
     * inverseBind は row-major 3x4(メッシュローカル → joint のバインドローカル)。
     * 骨格の階層や bind local TRS は持ちません(Skeleton アセットの責務)。
     */
    struct MeshSkinJoint final
    {
        uint64_t pathHash{ 0 };
        std::array<float, 12> inverseBind{ 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
    };

    /**
     * モーフターゲット(ブレンドシェイプ)1 個です。
     *
     * pointDeltas は point 位置のデルタ(未設定 = 0)、faceVertexNormalDeltas は任意の法線デルタ(未設定 = 0)。
     * どちらも論理サイズは対応する要素数と常に一致します(MeshDescriptor が要素追加時に伸ばします)。
     */
    struct MeshMorphTarget final
    {
        String name{};
        MeshAttributeChannel<Vector3f> pointDeltas{};
        MeshAttributeChannel<Vector3f> faceVertexNormalDeltas{};
    };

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

        /** point ごとのスキンウェイト(skin joint を持つメッシュだけが使います)。 */
        MeshAttributeChannel<MeshPointSkinWeights> skinWeights{};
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
