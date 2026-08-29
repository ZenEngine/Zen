#pragma once

#include <ZnMesh/MeshElements.h>

#include <initializer_list>
#include <ZnCore/Containers/Span.h>
#include <string_view>
#include <vector>

namespace zen
{
    /**
     * インポートやビルド工程で扱う編集用の中間メッシュ表現です。
     *
     * MeshDescriptor は共有位置である `points` と、ポリゴンの各角である
     * `faceVertices` を分けて持ちます。これは USD の points/faceVertices や
     * メッシュの頂点表現です。位置は MeshPointId で共有し、
     * 法線、タンジェント、UV、カラーは MeshFaceVertexId ごとに保持します。
     * これにより、同じ位置を共有したまま UV の切れ目やハードエッジを表現できます。
     *
     * エッジや point から faceVertex への参照は派生データです。読み取り時に必要なら
     * 自動で再構築されるため、通常の利用では RebuildConnectivity() を意識する必要はありません。
     * ただし遅延再構築はスレッド安全ではありません。同じ descriptor を複数スレッドから
     * 読む場合は、先に RebuildConnectivity()(または Validate())で接続情報を確定してください。
     */
    class MeshDescriptor final
    {
    public:
        /** すべての要素、属性、派生した接続情報を削除します。 */
        void Clear();

        /** おおよその要素数が分かっているインポータ向けにストレージを予約します。 */
        void Reserve(size_t pointCapacity, size_t polygonCapacity, size_t faceVertexCapacity);

        /** point を追加し、その ID を返します。 */
        [[nodiscard]] MeshPointId AddPoint(const Vector3f& position);

        /** 既存 point の位置を更新します。 */
        void SetPointPosition(MeshPointId point, const Vector3f& position);

        /** 既存 point の位置を返します。 */
        [[nodiscard]] const Vector3f& GetPointPosition(MeshPointId point) const noexcept;

        /** インポート元の point/control-point インデックスを記録します。 */
        void SetPointSourceIndex(MeshPointId point, uint32_t sourceIndex);

        /** point にインポート元インデックスが記録されている場合に true を返します。 */
        [[nodiscard]] bool HasPointSourceIndex(MeshPointId point) const noexcept;

        /** point のインポート元インデックスを返します。 */
        [[nodiscard]] uint32_t GetPointSourceIndex(MeshPointId point) const noexcept;

        /** polygon group を追加します。通常はインポート元の material slot に対応します。 */
        [[nodiscard]] MeshPolygonGroupId AddPolygonGroup(StringView name, uint32_t importedMaterialIndex = kInvalidMeshElementIndex);

        /**
         * point ID の並びから polygon を追加します。
         *
         * 渡された順序の各 point に対して新しい faceVertex を作成します。
         * 返される polygon は連続した faceVertex 範囲を持ち、その各要素は
         * GetPolygonFaceVertexId() で参照できます。
         */
        [[nodiscard]] MeshPolygonId AddPolygon(zen::Span<const MeshPointId> points, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0, MeshSmoothingMode smoothingMode = MeshSmoothingMode::Unspecified);

        /** initializer-list で指定できる AddPolygon() のオーバーロードです。 */
        [[nodiscard]] MeshPolygonId AddPolygon(std::initializer_list<MeshPointId> points, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0, MeshSmoothingMode smoothingMode = MeshSmoothingMode::Unspecified);

        /** 3 点 polygon を追加するための補助関数です。 */
        [[nodiscard]] MeshPolygonId AddTriangle(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0);

        /** 4 点 polygon を追加するための補助関数です。 */
        [[nodiscard]] MeshPolygonId AddQuad(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPointId point3, MeshPolygonGroupId polygonGroup = MeshPolygonGroupId::Invalid(), uint32_t smoothingGroup = 0);

        /**
         * 派生データであるエッジと point 接続情報を即座に再構築します。
         *
         * 接続情報の getter は必要に応じて遅延再構築するため、正しさのために必須ではありません。
         * ただし遅延再構築は const getter からキャッシュを書き換えるためスレッド安全ではありません。
         * 同じ descriptor を複数スレッドから読む場合は、並列読み取りの前にこれを呼んで
         * 接続情報を確定してください(以降 topology を変更しない限り const 読みは並列安全です)。
         */
        void RebuildConnectivity();

        /** 接続情報が構築済み(= const 読みが並列安全)の場合に true を返します。 */
        [[nodiscard]] bool IsConnectivityBuilt() const noexcept { return !_edgesDirty && !_pointConnectivityDirty; }

        /**
         * 各 polygon を earcut で三角形化し、outTriangles に追加します。
         *
         * これが唯一の正典三角形化です。index buffer/接線生成/collision/meshlet など、
         * 三角形を消費する側は必ずこの結果(MeshTriangle::sourcePolygon 付き)を使います。
         * earcut が完走しない非単純 polygon は fan にフォールバックし、
         * outNonSimplePolygons(非 null の場合)へ診断用に追加します。
         */
        void AppendTriangles(std::vector<MeshTriangle>& outTriangles, MeshWindingOrder winding = MeshWindingOrder::CounterClockwise, std::vector<MeshPolygonId>* outNonSimplePolygons = nullptr) const;

        /** faceVertex 空間の三角形リストを earcut で構築します。 */
        [[nodiscard]] std::vector<MeshTriangle> BuildTriangles(MeshWindingOrder winding = MeshWindingOrder::CounterClockwise, std::vector<MeshPolygonId>* outNonSimplePolygons = nullptr) const;

        /** earcut で三角形化した faceVertex ID を index buffer として追加します。 */
        void AppendTriangleFaceVertexIndices(std::vector<MeshFaceVertexId>& outIndices, MeshWindingOrder winding = MeshWindingOrder::CounterClockwise) const;

        /** earcut で三角形化した faceVertex index buffer を構築します。 */
        [[nodiscard]] std::vector<MeshFaceVertexId> BuildTriangleFaceVertexIndexBuffer(MeshWindingOrder winding = MeshWindingOrder::CounterClockwise) const;

        /** 要素範囲、派生接続情報、要求された属性の整合性を検証します。 */
        [[nodiscard]] bool Validate(std::vector<MeshValidationIssue>* outIssues = nullptr, const MeshValidationOptions& options = MeshValidationOptions{}) const;

        [[nodiscard]] size_t GetPointCount() const noexcept { return _pointPositions.size(); }
        [[nodiscard]] size_t GetFaceVertexCount() const noexcept { return _faceVertexPoints.size(); }
        [[nodiscard]] size_t GetPolygonCount() const noexcept { return _polygons.size(); }

        /** 派生エッジ数を返します。必要なら接続情報を再構築します。 */
        [[nodiscard]] size_t GetEdgeCount() const;

        [[nodiscard]] size_t GetPolygonGroupCount() const noexcept { return _polygonGroups.size(); }
        [[nodiscard]] size_t GetTriangleCount() const noexcept;

        [[nodiscard]] zen::Span<const Vector3f> GetPointPositions() const noexcept { return zen::Span<const Vector3f>{ _pointPositions.data(), _pointPositions.size() }; }
        [[nodiscard]] zen::Span<Vector3f> GetPointPositions() noexcept { return zen::Span<Vector3f>{ _pointPositions.data(), _pointPositions.size() }; }
        [[nodiscard]] zen::Span<const MeshPointId> GetFaceVertexPoints() const noexcept { return zen::Span<const MeshPointId>{ _faceVertexPoints.data(), _faceVertexPoints.size() }; }
        [[nodiscard]] zen::Span<const MeshPolygon> GetPolygons() const noexcept { return zen::Span<const MeshPolygon>{ _polygons.data(), _polygons.size() }; }

        /** 派生エッジの一覧を返します。必要なら接続情報を再構築します。 */
        [[nodiscard]] zen::Span<const MeshEdge> GetEdges() const;

        [[nodiscard]] zen::Span<const MeshPolygonGroup> GetPolygonGroups() const noexcept { return zen::Span<const MeshPolygonGroup>{ _polygonGroups.data(), _polygonGroups.size() }; }

        /** point ごとの派生接続情報を返します。必要なら再構築します。 */
        [[nodiscard]] zen::Span<const MeshPointConnectivity> GetPointConnectivity() const;

        /** faceVertex が参照している point を返します。 */
        [[nodiscard]] MeshPointId GetFaceVertexPoint(MeshFaceVertexId faceVertex) const noexcept;

        /** ID に対応する polygon を返します。 */
        [[nodiscard]] const MeshPolygon& GetPolygon(MeshPolygonId polygon) const noexcept;

        /** ID に対応する派生エッジを返します。必要なら接続情報を再構築します。 */
        [[nodiscard]] const MeshEdge& GetEdge(MeshEdgeId edge) const;

        /** ID に対応する polygon group を返します。 */
        [[nodiscard]] const MeshPolygonGroup& GetPolygonGroup(MeshPolygonGroupId polygonGroup) const noexcept;

        /** polygon 内のローカル角インデックスに対応する faceVertex ID を返します。 */
        [[nodiscard]] MeshFaceVertexId GetPolygonFaceVertexId(MeshPolygonId polygon, uint32_t localFaceVertexIndex) const noexcept;

        /** polygon が持つ faceVertex 範囲に対応する point ID の並びを返します。 */
        [[nodiscard]] zen::Span<const MeshPointId> GetPolygonFaceVertexPoints(MeshPolygonId polygon) const noexcept;

        /** edge に接続している faceVertex の一覧を返します。 */
        [[nodiscard]] zen::Span<const MeshFaceVertexId> GetEdgeFaceVertices(MeshEdgeId edge) const;

        /** edge に接続している polygon の一覧を返します。 */
        [[nodiscard]] zen::Span<const MeshPolygonId> GetEdgePolygons(MeshEdgeId edge) const;

        /** point に接続している faceVertex の一覧を返します。 */
        [[nodiscard]] zen::Span<const MeshFaceVertexId> GetPointFaceVertices(MeshPointId point) const;

        /** faceVertex に法線を設定します。 */
        void SetFaceVertexNormal(MeshFaceVertexId faceVertex, const Vector3f& normal);

        /** faceVertex にタンジェントを設定します。 */
        void SetFaceVertexTangent(MeshFaceVertexId faceVertex, const Vector3f& tangent);

        /** faceVertex にバイタンジェントを設定します。 */
        void SetFaceVertexBitangent(MeshFaceVertexId faceVertex, const Vector3f& bitangent);

        /** faceVertex の UV チャンネルを設定します。 */
        void SetFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel, const MeshTexCoord2f& texCoord);

        /** faceVertex のカラー チャンネルを設定します。 */
        void SetFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel, const LinearColor& color);

        /** polygon 内のローカル角に法線を設定します。 */
        void SetPolygonFaceVertexNormal(MeshPolygonId polygon, uint32_t localFaceVertexIndex, const Vector3f& normal);

        /** polygon 内のローカル角に UV チャンネルを設定します。 */
        void SetPolygonFaceVertexTexCoord(MeshPolygonId polygon, uint32_t localFaceVertexIndex, uint32_t channel, const MeshTexCoord2f& texCoord);

        /** polygon 内のローカル角にカラー チャンネルを設定します。 */
        void SetPolygonFaceVertexColor(MeshPolygonId polygon, uint32_t localFaceVertexIndex, uint32_t channel, const LinearColor& color);

        [[nodiscard]] bool HasFaceVertexNormal(MeshFaceVertexId faceVertex) const noexcept;
        [[nodiscard]] bool HasFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;
        [[nodiscard]] bool HasFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;

        [[nodiscard]] const Vector3f& GetFaceVertexNormal(MeshFaceVertexId faceVertex) const noexcept;
        [[nodiscard]] const MeshTexCoord2f& GetFaceVertexTexCoord(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;
        [[nodiscard]] const LinearColor& GetFaceVertexColor(MeshFaceVertexId faceVertex, uint32_t channel) const noexcept;

        /**
         * faceVertex 属性チャンネルを読み取り専用で直接参照します。
         *
         * 書き込みは Set*() 系のみです。チャンネルのサイズ変更は MeshDescriptor だけが行い、
         * 「論理サイズ == faceVertex 数」の不変条件を外から壊せないようにしています。
         */
        [[nodiscard]] const MeshFaceVertexAttributes& FaceVertexAttributes() const noexcept { return _faceVertexAttributes; }

        /** point 属性チャンネルを読み取り専用で直接参照します(書き込みは Set*() 系のみ)。 */
        [[nodiscard]] const MeshPointAttributes& PointAttributes() const noexcept { return _pointAttributes; }

        /**
         * 各 polygon の面法線をジオメトリから計算して返します。
         *
         * 返される配列は polygon ID と同じ順番です。縮退 polygon には安定したフォールバック法線を返します。
         */
        [[nodiscard]] std::vector<Vector3f> ComputePolygonNormals() const;

        /**
         * ジオメトリから faceVertex 法線を計算して設定します。
         *
         * 各 faceVertex では、その point まわりで soft edge を通って到達できる polygon fan だけを平均します。
         * そのため、同じ point を共有していても edge で接続していない別パーツの法線は混ざりません。
         * すでに設定済みの法線は上書きされます。
         */
        void ComputeFaceVertexNormals(const MeshNormalGenerationOptions& options = {});

    private:
        void InvalidateConnectivity();
        void EnsureConnectivity() const;
        void EnsureEdges() const;
        void EnsurePointConnectivity() const;
        void RebuildEdges();
        void RebuildPointConnectivity();

        std::vector<Vector3f> _pointPositions{};
        std::vector<MeshPointId> _faceVertexPoints{};
        std::vector<MeshPolygon> _polygons{};
        std::vector<MeshEdge> _edges{};
        std::vector<MeshEdgeConnectivity> _edgeConnectivity{};
        std::vector<MeshFaceVertexId> _faceVertexRefsByEdge{};
        std::vector<MeshPolygonId> _polygonRefsByEdge{};
        std::vector<MeshPolygonGroup> _polygonGroups{};
        std::vector<MeshPointConnectivity> _pointConnectivity{};
        std::vector<MeshFaceVertexId> _faceVertexRefsByPoint{};
        MeshPointAttributes _pointAttributes{};
        MeshFaceVertexAttributes _faceVertexAttributes{};
        // エッジと point 接続は独立に遅延再構築する(片方だけ要求されたときに両方作らない)。
        bool _edgesDirty{};
        bool _pointConnectivityDirty{};
    };
}
