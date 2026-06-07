#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>

#include <cmath>
#include <vector>

namespace zen
{
    namespace
    {
        // ポリゴンの面法線を Newell 法で計算 (正規化済み)
        [[nodiscard]] Vector3f ComputeNormalizedFaceNormal(const MeshPolygon& polygon, const std::vector<MeshPointId>& fvPoints, const std::vector<Vector3f>& positions) noexcept
        {
            float nx = 0.0f, ny = 0.0f, nz = 0.0f;
            const uint32_t base = polygon.firstFaceVertex.GetValue();
            const uint32_t count = polygon.faceVertexCount;

            for (uint32_t i = 0; i < count; ++i)
            {
                const Vector3f& curr = positions[fvPoints[base + i].GetValue()];
                const Vector3f& next = positions[fvPoints[base + (i + 1) % count].GetValue()];
                nx += (curr.GetY() - next.GetY()) * (curr.GetZ() + next.GetZ());
                ny += (curr.GetZ() - next.GetZ()) * (curr.GetX() + next.GetX());
                nz += (curr.GetX() - next.GetX()) * (curr.GetY() + next.GetY());
            }

            const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (len < 1e-8f)
                return Vector3f{ 0.0f, 1.0f, 0.0f };

            return Vector3f{ nx / len, ny / len, nz / len };
        }
    }

    void MeshDescriptor::ComputeFaceVertexNormals(float creaseAngleThresholdRadians)
    {
        EnsureConnectivity();

        const float cosCrease = std::cos(creaseAngleThresholdRadians);

        // 各ポリゴンの面法線を計算
        const auto polygonCount = static_cast<uint32_t>(_polygons.size());
        std::vector<Vector3f> faceNormals;
        faceNormals.reserve(polygonCount);
        for (const MeshPolygon& polygon : _polygons)
            faceNormals.push_back(ComputeNormalizedFaceNormal(polygon, _faceVertexPoints, _pointPositions));

        // faceVertex → polygonIndex の逆引きテーブル
        const auto fvCount = static_cast<uint32_t>(_faceVertexPoints.size());
        std::vector<uint32_t> fvToPolygon(fvCount, kInvalidMeshElementIndex);
        for (uint32_t pi = 0; pi < polygonCount; ++pi)
        {
            const MeshPolygon& polygon = _polygons[pi];
            for (uint32_t lv = 0; lv < polygon.faceVertexCount; ++lv)
                fvToPolygon[polygon.firstFaceVertex.GetValue() + lv] = pi;
        }

        // 各 faceVertex の法線を隣接ポリゴンから平均して設定
        for (uint32_t pi = 0; pi < polygonCount; ++pi)
        {
            const MeshPolygon& polygon = _polygons[pi];
            const Vector3f& faceNormal = faceNormals[pi];

            for (uint32_t lv = 0; lv < polygon.faceVertexCount; ++lv)
            {
                const uint32_t fvIdx = polygon.firstFaceVertex.GetValue() + lv;
                MeshFaceVertexId fvId{ fvIdx };
                MeshPointId pointId = _faceVertexPoints[fvIdx];

                float sumX = faceNormal.GetX();
                float sumY = faceNormal.GetY();
                float sumZ = faceNormal.GetZ();

                for (MeshFaceVertexId adjFv : GetPointFaceVertices(pointId))
                {
                    if (adjFv == fvId)
                        continue;

                    const uint32_t adjPi = fvToPolygon[adjFv.GetValue()];
                    if (adjPi == kInvalidMeshElementIndex)
                        continue;

                    const MeshPolygon& adjPolygon = _polygons[adjPi];
                    const Vector3f& adjNormal = faceNormals[adjPi];

                    bool shouldSmooth;
                    if (polygon.smoothingGroup != 0 && adjPolygon.smoothingGroup != 0)
                    {
                        // スムージンググループのビットが重なる場合に平滑化
                        shouldSmooth = (polygon.smoothingGroup & adjPolygon.smoothingGroup) != 0;
                    }
                    else
                    {
                        // スムージンググループ未設定: 角度閾値にフォールバック
                        const float dot = Vector3f::Dot(faceNormal, adjNormal);
                        shouldSmooth = (dot >= cosCrease);
                    }

                    if (shouldSmooth)
                    {
                        sumX += adjNormal.GetX();
                        sumY += adjNormal.GetY();
                        sumZ += adjNormal.GetZ();
                    }
                }

                // 合算した法線を正規化して設定
                const float len = std::sqrt(sumX * sumX + sumY * sumY + sumZ * sumZ);
                const Vector3f smoothed = (len < 1e-8f)
                    ? faceNormal
                    : Vector3f{ sumX / len, sumY / len, sumZ / len };

                SetFaceVertexNormal(fvId, smoothed);
            }
        }
    }
}
