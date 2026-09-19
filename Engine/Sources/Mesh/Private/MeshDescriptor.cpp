#include <ZnMesh/MeshDescriptor.h>
#include <ZnCore/Containers/Span.h>

#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace zen
{
    namespace
    {
        [[nodiscard]] uint32_t DescriptorToElementIndex(size_t value) noexcept
        {
            ZEN_EXPECTS(value < kInvalidMeshElementIndex);
            return static_cast<uint32_t>(value);
        }

        [[nodiscard]] bool DescriptorIsValidIndex(uint32_t value, size_t size) noexcept
        {
            return value < size;
        }

        [[nodiscard]] MeshTriangle MakeDescriptorTriangle(MeshFaceVertexId faceVertex0, MeshFaceVertexId faceVertex1, MeshFaceVertexId faceVertex2, MeshWindingOrder winding, MeshPolygonId sourcePolygon) noexcept
        {
            if (winding == MeshWindingOrder::CounterClockwise)
                return MeshTriangle{ faceVertex0, faceVertex1, faceVertex2, sourcePolygon };

            return MeshTriangle{ faceVertex0, faceVertex2, faceVertex1, sourcePolygon };
        }

        void PushDescriptorTriangle(std::vector<MeshTriangle>& outTriangles, MeshFaceVertexId faceVertex0, MeshFaceVertexId faceVertex1, MeshFaceVertexId faceVertex2, MeshWindingOrder winding, MeshPolygonId sourcePolygon)
        {
            MeshFaceVertexId vertices[3]{ faceVertex0, faceVertex1, faceVertex2 };
            uint32_t first = 0;
            if (vertices[1].GetValue() < vertices[first].GetValue())
                first = 1;
            if (vertices[2].GetValue() < vertices[first].GetValue())
                first = 2;

            outTriangles.push_back(MakeDescriptorTriangle(vertices[first], vertices[(first + 1) % 3], vertices[(first + 2) % 3], winding, sourcePolygon));
        }

        void AppendFanTriangles(uint32_t firstFaceVertexIndex, uint32_t faceVertexCount, std::vector<MeshTriangle>& outTriangles, MeshWindingOrder winding, MeshPolygonId sourcePolygon)
        {
            MeshFaceVertexId firstFaceVertex{ firstFaceVertexIndex };
            for (uint32_t localFaceVertexIndex = 1; localFaceVertexIndex + 1 < faceVertexCount; ++localFaceVertexIndex)
            {
                MeshFaceVertexId faceVertex1{ firstFaceVertexIndex + localFaceVertexIndex };
                MeshFaceVertexId faceVertex2{ firstFaceVertexIndex + localFaceVertexIndex + 1 };
                outTriangles.push_back(MakeDescriptorTriangle(firstFaceVertex, faceVertex1, faceVertex2, winding, sourcePolygon));
            }
        }

        struct Vec2f { float x{}; float y{}; };

        // (b - a) × (p - a): 正なら p は a→b の左側 (CCW)
        [[nodiscard]] float EdgeSide2D(Vec2f a, Vec2f b, Vec2f p) noexcept
        {
            return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        }

        // CCW三角形 (a,b,c) に p が含まれるか（境界上を含む）
        [[nodiscard]] bool IsPointInTriangle2D(Vec2f p, Vec2f a, Vec2f b, Vec2f c) noexcept
        {
            return EdgeSide2D(a, b, p) >= 0.0f
                && EdgeSide2D(b, c, p) >= 0.0f
                && EdgeSide2D(c, a, p) >= 0.0f;
        }

        // ポリゴンの法線を Newell 法で計算 (正規化しない)
        [[nodiscard]] Vector3f ComputePolygonNormal(zen::Span<const MeshPointId> faceVertexPoints, const std::vector<Vector3f>& positions) noexcept
        {
            float nx = 0.0f, ny = 0.0f, nz = 0.0f;
            const size_t n = faceVertexPoints.size();
            for (size_t i = 0; i < n; ++i)
            {
                const Vector3f& curr = positions[faceVertexPoints[i].GetValue()];
                const Vector3f& next = positions[faceVertexPoints[(i + 1) % n].GetValue()];
                nx += (curr.GetY() - next.GetY()) * (curr.GetZ() + next.GetZ());
                ny += (curr.GetZ() - next.GetZ()) * (curr.GetX() + next.GetX());
                nz += (curr.GetX() - next.GetX()) * (curr.GetY() + next.GetY());
            }
            return Vector3f{ nx, ny, nz };
        }

        // 3D位置をポリゴン法線の支配軸で 2D に投影。CCW になるよう軸を選ぶ
        [[nodiscard]] Vec2f ProjectTo2D(const Vector3f& p, const Vector3f& normal) noexcept
        {
            const float ax = std::abs(normal.GetX());
            const float ay = std::abs(normal.GetY());
            const float az = std::abs(normal.GetZ());

            if (ax >= ay && ax >= az)
                return normal.GetX() > 0.0f ? Vec2f{ p.GetY(), p.GetZ() } : Vec2f{ p.GetZ(), p.GetY() };
            if (ay >= ax && ay >= az)
                return normal.GetY() > 0.0f ? Vec2f{ p.GetZ(), p.GetX() } : Vec2f{ p.GetX(), p.GetZ() };

            return normal.GetZ() > 0.0f ? Vec2f{ p.GetX(), p.GetY() } : Vec2f{ p.GetY(), p.GetX() };
        }

        // Earcut 三角化: CCW ポリゴンを前提とし、vertex 1 を起点に処理することで
        // 凸ポリゴンの出力が fan と同一になる
        void EarcutPolygon(
            zen::Span<const MeshPointId> faceVertexPoints,
            const std::vector<Vector3f>& positions,
            uint32_t firstFaceVertexIndex,
            std::vector<MeshTriangle>& outTriangles,
            MeshWindingOrder winding,
            MeshPolygonId sourcePolygon)
        {
            const size_t n = faceVertexPoints.size();
            if (n < 3)
                return;

            // 投影に使う法線
            const Vector3f normal = ComputePolygonNormal(faceVertexPoints, positions);

            // 2D 座標と faceVertex ID の対応リストを構築
            struct EarcutVertex { Vec2f pos{}; MeshFaceVertexId fvId{}; };
            std::vector<EarcutVertex> verts(n);
            for (size_t i = 0; i < n; ++i)
            {
                const Vector3f& p = positions[faceVertexPoints[i].GetValue()];
                verts[i].pos = ProjectTo2D(p, normal);
                verts[i].fvId = MeshFaceVertexId{ firstFaceVertexIndex + static_cast<uint32_t>(i) };
            }

            // 符号付き面積を確認。負なら頂点順を反転して CCW に統一する
            float area = 0.0f;
            for (size_t i = 0; i < n; ++i)
            {
                const Vec2f& a = verts[i].pos;
                const Vec2f& b = verts[(i + 1) % n].pos;
                area += a.x * b.y - b.x * a.y;
            }
            if (area < 0.0f)
                std::reverse(verts.begin(), verts.end());

            // 三角形はそのまま出力
            if (n == 3)
            {
                PushDescriptorTriangle(outTriangles, verts[0].fvId, verts[1].fvId, verts[2].fvId, winding, sourcePolygon);
                return;
            }

            // Earcut: prev/next の双方向リスト
            std::vector<size_t> prev(n), next(n);
            for (size_t i = 0; i < n; ++i)
            {
                prev[i] = (i + n - 1) % n;
                next[i] = (i + 1) % n;
            }

            size_t remaining = n;
            size_t i = 1; // vertex 1 から始めることで凸ポリゴンの出力が fan と一致する
            size_t failCount = 0;

            while (remaining > 3 && failCount < remaining)
            {
                const Vec2f& pv = verts[prev[i]].pos;
                const Vec2f& cv = verts[i].pos;
                const Vec2f& nv = verts[next[i]].pos;

                // 凸頂点かどうか (CCW: cross > 0)
                const float cross = EdgeSide2D(pv, cv, nv);
                bool isEar = (cross > 0.0f);

                if (isEar)
                {
                    // prev と next 以外の頂点が三角形内にないか確認
                    size_t j = next[next[i]];
                    while (j != prev[i])
                    {
                        if (IsPointInTriangle2D(verts[j].pos, pv, cv, nv))
                        {
                            isEar = false;
                            break;
                        }
                        j = next[j];
                    }
                }

                if (isEar)
                {
                    PushDescriptorTriangle(outTriangles, verts[prev[i]].fvId, verts[i].fvId, verts[next[i]].fvId, winding, sourcePolygon);
                    next[prev[i]] = next[i];
                    prev[next[i]] = prev[i];
                    i = next[i];
                    --remaining;
                    failCount = 0;
                }
                else
                {
                    i = next[i];
                    ++failCount;
                }
            }

            // 残った三角形を出力
            if (remaining == 3)
            {
                const size_t a = i;
                const size_t b = next[a];
                const size_t c = next[b];
                PushDescriptorTriangle(outTriangles, verts[a].fvId, verts[b].fvId, verts[c].fvId, winding, sourcePolygon);
            }
        }
    }

    void MeshDescriptor::Clear()
    {
        _pointPositions.clear();
        _faceVertexPoints.clear();
        _polygons.clear();
        _edges.clear();
        _edgeConnectivity.clear();
        _faceVertexRefsByEdge.clear();
        _polygonRefsByEdge.clear();
        _polygonGroups.clear();
        _skinJoints.clear();
        _morphTargets.clear();
        for (MeshAttributeSet& set : _customAttributes)
            set.Clear();
        _pointConnectivity.clear();
        _faceVertexRefsByPoint.clear();
        _pointAttributes.Clear();
        _faceVertexAttributes.Clear();
        _edgesDirty = false;
        _pointConnectivityDirty = false;
    }

    void MeshDescriptor::Reserve(size_t pointCapacity, size_t polygonCapacity, size_t faceVertexCapacity)
    {
        _pointPositions.reserve(pointCapacity);
        _faceVertexPoints.reserve(faceVertexCapacity);
        _polygons.reserve(polygonCapacity);
        _pointConnectivity.reserve(pointCapacity);
        _faceVertexRefsByPoint.reserve(faceVertexCapacity);
        _pointAttributes.Reserve(pointCapacity);
        _faceVertexAttributes.Reserve(faceVertexCapacity);
        for (MeshMorphTarget& target : _morphTargets)
        {
            target.pointDeltas.Reserve(pointCapacity);
            target.faceVertexNormalDeltas.Reserve(faceVertexCapacity);
        }
        _customAttributes[static_cast<size_t>(MeshElementKind::Point)].Reserve(pointCapacity);
        _customAttributes[static_cast<size_t>(MeshElementKind::FaceVertex)].Reserve(faceVertexCapacity);
        _customAttributes[static_cast<size_t>(MeshElementKind::Polygon)].Reserve(polygonCapacity);
    }

    MeshPointId MeshDescriptor::AddPoint(const Vector3f& position)
    {
        MeshPointId point{ DescriptorToElementIndex(_pointPositions.size()) };
        _pointPositions.push_back(position);
        _pointConnectivity.emplace_back();
        _pointAttributes.PushPoint();
        for (MeshMorphTarget& target : _morphTargets)
            target.pointDeltas.PushDefault();
        _customAttributes[static_cast<size_t>(MeshElementKind::Point)].PushDefault();
        return point;
    }

    void MeshDescriptor::SetPointPosition(MeshPointId point, const Vector3f& position)
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()));
        _pointPositions[point.GetValue()] = position;
    }

    const Vector3f& MeshDescriptor::GetPointPosition(MeshPointId point) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()));
        return _pointPositions[point.GetValue()];
    }

    MeshSkinJointId MeshDescriptor::AddSkinJoint(uint64_t pathHash, zen::Span<const float> inverseBind3x4)
    {
        ZEN_EXPECTS(inverseBind3x4.size() == 12);
        ZEN_EXPECTS(_skinJoints.size() < static_cast<size_t>(std::numeric_limits<uint16_t>::max()));
        MeshSkinJointId joint{ DescriptorToElementIndex(_skinJoints.size()) };
        MeshSkinJoint& entry = _skinJoints.emplace_back();
        entry.pathHash = pathHash;
        std::copy_n(inverseBind3x4.data(), 12, entry.inverseBind.begin());
        return joint;
    }

    const MeshSkinJoint& MeshDescriptor::GetSkinJoint(MeshSkinJointId joint) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(joint.GetValue(), _skinJoints.size()));
        return _skinJoints[joint.GetValue()];
    }

    MeshPolygonGroupId MeshDescriptor::AddPolygonGroup(StringView name, uint32_t importedMaterialIndex)
    {
        MeshPolygonGroupId polygonGroup{ DescriptorToElementIndex(_polygonGroups.size()) };
        MeshPolygonGroup& group = _polygonGroups.emplace_back();
        group.name = name;
        group.importedMaterialIndex = importedMaterialIndex;
        _customAttributes[static_cast<size_t>(MeshElementKind::PolygonGroup)].PushDefault();
        return polygonGroup;
    }

    MeshMorphTargetId MeshDescriptor::AddMorphTarget(StringView name)
    {
        MeshMorphTargetId target{ DescriptorToElementIndex(_morphTargets.size()) };
        MeshMorphTarget& entry = _morphTargets.emplace_back();
        entry.name = name;
        entry.pointDeltas.Resize(_pointPositions.size());
        entry.faceVertexNormalDeltas.Resize(_faceVertexPoints.size());
        return target;
    }

    MeshMorphTargetId MeshDescriptor::FindMorphTarget(StringView name) const noexcept
    {
        for (size_t i = 0; i < _morphTargets.size(); ++i)
        {
            if (_morphTargets[i].name == name)
                return MeshMorphTargetId{ static_cast<uint32_t>(i) };
        }
        return MeshMorphTargetId::Invalid();
    }

    const MeshMorphTarget& MeshDescriptor::GetMorphTarget(MeshMorphTargetId target) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(target.GetValue(), _morphTargets.size()));
        return _morphTargets[target.GetValue()];
    }

    void MeshDescriptor::SetMorphPointDelta(MeshMorphTargetId target, MeshPointId point, const Vector3f& delta)
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(target.GetValue(), _morphTargets.size()));
        ZEN_EXPECTS(DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()));
        _morphTargets[target.GetValue()].pointDeltas.Set(point.GetValue(), delta);
    }

    bool MeshDescriptor::HasMorphPointDelta(MeshMorphTargetId target, MeshPointId point) const noexcept
    {
        return DescriptorIsValidIndex(target.GetValue(), _morphTargets.size())
            && _morphTargets[target.GetValue()].pointDeltas.Has(point.GetValue());
    }

    Vector3f MeshDescriptor::GetMorphPointDelta(MeshMorphTargetId target, MeshPointId point) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(target.GetValue(), _morphTargets.size()));
        return _morphTargets[target.GetValue()].pointDeltas.GetOr(point.GetValue(), Vector3f{ 0.0f, 0.0f, 0.0f });
    }

    void MeshDescriptor::SetMorphFaceVertexNormalDelta(MeshMorphTargetId target, MeshFaceVertexId faceVertex, const Vector3f& delta)
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(target.GetValue(), _morphTargets.size()));
        ZEN_EXPECTS(DescriptorIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        _morphTargets[target.GetValue()].faceVertexNormalDeltas.Set(faceVertex.GetValue(), delta);
    }

    bool MeshDescriptor::HasMorphFaceVertexNormalDelta(MeshMorphTargetId target, MeshFaceVertexId faceVertex) const noexcept
    {
        return DescriptorIsValidIndex(target.GetValue(), _morphTargets.size())
            && _morphTargets[target.GetValue()].faceVertexNormalDeltas.Has(faceVertex.GetValue());
    }

    Vector3f MeshDescriptor::GetMorphFaceVertexNormalDelta(MeshMorphTargetId target, MeshFaceVertexId faceVertex) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(target.GetValue(), _morphTargets.size()));
        return _morphTargets[target.GetValue()].faceVertexNormalDeltas.GetOr(faceVertex.GetValue(), Vector3f{ 0.0f, 0.0f, 0.0f });
    }

    MeshAttributeHandle MeshDescriptor::AddCustomAttribute(MeshElementKind kind, StringView name, MeshAttributeType type)
    {
        ZEN_EXPECTS(kind < MeshElementKind::Count);
        MeshAttributeSet& set = CustomAttributesMutable(kind);
        // 論理サイズは常に要素数と一致させる(要素追加が先行していても追随)。
        set.Resize(GetElementCount(kind));
        return MeshAttributeHandle{ kind, set.Add(name, type) };
    }

    MeshAttributeHandle MeshDescriptor::FindCustomAttribute(MeshElementKind kind, StringView name) const noexcept
    {
        ZEN_EXPECTS(kind < MeshElementKind::Count);
        return MeshAttributeHandle{ kind, CustomAttributes(kind).Find(name) };
    }

    const MeshAttributeSet& MeshDescriptor::CustomAttributes(MeshElementKind kind) const noexcept
    {
        ZEN_EXPECTS(kind < MeshElementKind::Count);
        return _customAttributes[static_cast<size_t>(kind)];
    }

    MeshAttributeSet& MeshDescriptor::CustomAttributesMutable(MeshElementKind kind) noexcept
    {
        ZEN_EXPECTS(kind < MeshElementKind::Count);
        return _customAttributes[static_cast<size_t>(kind)];
    }

    size_t MeshDescriptor::GetElementCount(MeshElementKind kind) const noexcept
    {
        switch (kind)
        {
        case MeshElementKind::Point: return _pointPositions.size();
        case MeshElementKind::FaceVertex: return _faceVertexPoints.size();
        case MeshElementKind::Polygon: return _polygons.size();
        case MeshElementKind::PolygonGroup: return _polygonGroups.size();
        default: return 0;
        }
    }

    MeshPolygonId MeshDescriptor::AddPolygon(zen::Span<const MeshPointId> points, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup, MeshSmoothingMode smoothingMode)
    {
        if (points.size() < 3)
            return MeshPolygonId::Invalid();

        if (polygonGroup.IsValid() && !DescriptorIsValidIndex(polygonGroup.GetValue(), _polygonGroups.size()))
            return MeshPolygonId::Invalid();

        for (MeshPointId point : points)
        {
            if (!DescriptorIsValidIndex(point.GetValue(), _pointPositions.size()))
                return MeshPolygonId::Invalid();
        }

        InvalidateConnectivity();

        MeshPolygonId polygonId{ DescriptorToElementIndex(_polygons.size()) };
        MeshFaceVertexId firstFaceVertex{ DescriptorToElementIndex(_faceVertexPoints.size()) };

        MeshPolygon& polygon = _polygons.emplace_back();
        polygon.firstFaceVertex = firstFaceVertex;
        polygon.faceVertexCount = DescriptorToElementIndex(points.size());
        polygon.polygonGroup = polygonGroup;
        polygon.smoothingGroup = smoothingGroup;
        polygon.smoothingMode = smoothingMode;

        _faceVertexPoints.insert(_faceVertexPoints.end(), points.begin(), points.end());
        MeshAttributeSet& faceVertexCustom = _customAttributes[static_cast<size_t>(MeshElementKind::FaceVertex)];
        for (size_t faceVertexIndex = 0; faceVertexIndex < points.size(); ++faceVertexIndex)
        {
            (void)faceVertexIndex;
            _faceVertexAttributes.PushFaceVertex();
            faceVertexCustom.PushDefault();
            for (MeshMorphTarget& target : _morphTargets)
                target.faceVertexNormalDeltas.PushDefault();
        }
        _customAttributes[static_cast<size_t>(MeshElementKind::Polygon)].PushDefault();

        return polygonId;
    }

    MeshPolygonId MeshDescriptor::AddPolygon(std::initializer_list<MeshPointId> points, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup, MeshSmoothingMode smoothingMode)
    {
        return AddPolygon(zen::Span<const MeshPointId>{ points.begin(), points.size() }, polygonGroup, smoothingGroup, smoothingMode);
    }

    MeshPolygonId MeshDescriptor::AddTriangle(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup)
    {
        std::array<MeshPointId, 3> points{ point0, point1, point2 };
        return AddPolygon(points, polygonGroup, smoothingGroup);
    }

    MeshPolygonId MeshDescriptor::AddQuad(MeshPointId point0, MeshPointId point1, MeshPointId point2, MeshPointId point3, MeshPolygonGroupId polygonGroup, uint32_t smoothingGroup)
    {
        std::array<MeshPointId, 4> points{ point0, point1, point2, point3 };
        return AddPolygon(points, polygonGroup, smoothingGroup);
    }

    void MeshDescriptor::AppendTriangles(std::vector<MeshTriangle>& outTriangles, MeshWindingOrder winding, std::vector<MeshPolygonId>* outNonSimplePolygons) const
    {
        outTriangles.reserve(outTriangles.size() + GetTriangleCount());

        for (uint32_t polygonIndex = 0; polygonIndex < static_cast<uint32_t>(_polygons.size()); ++polygonIndex)
        {
            const MeshPolygon& polygon = _polygons[polygonIndex];
            if (polygon.faceVertexCount < 3)
                continue;

            const MeshPolygonId polygonId{ polygonIndex };
            const uint32_t firstFV = polygon.firstFaceVertex.GetValue();
            const zen::Span<const MeshPointId> fvPoints{ _faceVertexPoints.data() + firstFV, polygon.faceVertexCount };
            const size_t triangleCountBefore = outTriangles.size();
            EarcutPolygon(fvPoints, _pointPositions, firstFV, outTriangles, winding, polygonId);
            if (outTriangles.size() != triangleCountBefore + polygon.faceVertexCount - 2)
            {
                // 非単純(自己交差/重複点)ポリゴン: earcut が完走しない。fan で埋めて幾何を保持しつつ、
                // 静かな成功にはせず outNonSimplePolygons へ報告する(cook 入口が警告として表面化する)。
                if (outNonSimplePolygons)
                    outNonSimplePolygons->push_back(polygonId);
                outTriangles.resize(triangleCountBefore);
                AppendFanTriangles(firstFV, polygon.faceVertexCount, outTriangles, winding, polygonId);
            }
        }
    }

    std::vector<MeshTriangle> MeshDescriptor::BuildTriangles(MeshWindingOrder winding, std::vector<MeshPolygonId>* outNonSimplePolygons) const
    {
        std::vector<MeshTriangle> triangles{};
        AppendTriangles(triangles, winding, outNonSimplePolygons);
        return triangles;
    }

    void MeshDescriptor::AppendTriangleFaceVertexIndices(std::vector<MeshFaceVertexId>& outIndices, MeshWindingOrder winding) const
    {
        outIndices.reserve(outIndices.size() + GetTriangleCount() * 3);

        for (const MeshTriangle& triangle : BuildTriangles(winding))
        {
            outIndices.push_back(triangle.faceVertex0);
            outIndices.push_back(triangle.faceVertex1);
            outIndices.push_back(triangle.faceVertex2);
        }
    }

    std::vector<MeshFaceVertexId> MeshDescriptor::BuildTriangleFaceVertexIndexBuffer(MeshWindingOrder winding) const
    {
        std::vector<MeshFaceVertexId> indices{};
        AppendTriangleFaceVertexIndices(indices, winding);
        return indices;
    }

    size_t MeshDescriptor::GetTriangleCount() const noexcept
    {
        size_t triangleCount = 0;
        for (const MeshPolygon& polygon : _polygons)
        {
            if (polygon.faceVertexCount >= 3)
                triangleCount += polygon.faceVertexCount - 2;
        }
        return triangleCount;
    }

    size_t MeshDescriptor::GetEdgeCount() const
    {
        EnsureEdges();
        return _edges.size();
    }

    zen::Span<const MeshEdge> MeshDescriptor::GetEdges() const
    {
        EnsureEdges();
        return zen::Span<const MeshEdge>{ _edges.data(), _edges.size() };
    }

    zen::Span<const MeshPointConnectivity> MeshDescriptor::GetPointConnectivity() const
    {
        EnsurePointConnectivity();
        return zen::Span<const MeshPointConnectivity>{ _pointConnectivity.data(), _pointConnectivity.size() };
    }

    MeshPointId MeshDescriptor::GetFaceVertexPoint(MeshFaceVertexId faceVertex) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(faceVertex.GetValue(), _faceVertexPoints.size()));
        return _faceVertexPoints[faceVertex.GetValue()];
    }

    const MeshPolygon& MeshDescriptor::GetPolygon(MeshPolygonId polygon) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(polygon.GetValue(), _polygons.size()));
        return _polygons[polygon.GetValue()];
    }

    const MeshEdge& MeshDescriptor::GetEdge(MeshEdgeId edge) const
    {
        EnsureEdges();
        ZEN_EXPECTS(DescriptorIsValidIndex(edge.GetValue(), _edges.size()));
        return _edges[edge.GetValue()];
    }

    const MeshPolygonGroup& MeshDescriptor::GetPolygonGroup(MeshPolygonGroupId polygonGroup) const noexcept
    {
        ZEN_EXPECTS(DescriptorIsValidIndex(polygonGroup.GetValue(), _polygonGroups.size()));
        return _polygonGroups[polygonGroup.GetValue()];
    }

    MeshFaceVertexId MeshDescriptor::GetPolygonFaceVertexId(MeshPolygonId polygonId, uint32_t localFaceVertexIndex) const noexcept
    {
        const MeshPolygon& polygon = GetPolygon(polygonId);
        ZEN_EXPECTS(localFaceVertexIndex < polygon.faceVertexCount);
        return MeshFaceVertexId{ polygon.firstFaceVertex.GetValue() + localFaceVertexIndex };
    }

    zen::Span<const MeshPointId> MeshDescriptor::GetPolygonFaceVertexPoints(MeshPolygonId polygonId) const noexcept
    {
        const MeshPolygon& polygon = GetPolygon(polygonId);
        return zen::Span<const MeshPointId>{ _faceVertexPoints.data() + polygon.firstFaceVertex.GetValue(), polygon.faceVertexCount };
    }
}

// モジュール宣言(登録 + 静的リンクアンカー + DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, Mesh)
