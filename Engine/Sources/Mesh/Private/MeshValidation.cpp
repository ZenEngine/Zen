#include <ZnMesh/MeshTypes.h>
#include <ZnCore/Strings/String.h>
#include <ZnMesh/MeshAttributeChannel.h>
#include <ZnMesh/MeshElements.h>
#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace zen
{
    namespace
    {
        [[nodiscard]] uint32_t ValidationToElementIndex(size_t value) noexcept
        {
            ZEN_EXPECTS(value < kInvalidMeshElementIndex);
            return static_cast<uint32_t>(value);
        }

        [[nodiscard]] bool ValidationIsValidIndex(uint32_t value, size_t size) noexcept
        {
            return value < size;
        }

        void AddIssue(std::vector<MeshValidationIssue>* issues, MeshValidationSeverity severity, MeshValidationCode code, uint32_t elementIndex, StringView message)
        {
            if (!issues)
                return;

            MeshValidationIssue issue{};
            issue.severity = severity;
            issue.code = code;
            issue.elementIndex = elementIndex;
            issue.message = message;
            issues->push_back(issue);
        }

        template<typename T>
        [[nodiscard]] bool IsCompleteFaceVertexChannel(const MeshAttributeChannel<T>& channel, size_t faceVertexCount) noexcept
        {
            return channel.Size() == faceVertexCount && channel.IsComplete();
        }
    }

    bool MeshDescriptor::Validate(std::vector<MeshValidationIssue>* outIssues, const MeshValidationOptions& options) const
    {
        EnsureConnectivity();

        if (outIssues)
            outIssues->clear();

        bool isValid = true;

        // point 位置の非有限値(NaN/Inf)は後段(法線生成/接線/bounds)を静かに壊すため常に検査する。
        for (size_t pointIndex = 0; pointIndex < _pointPositions.size(); ++pointIndex)
        {
            const Vector3f& position = _pointPositions[pointIndex];
            if (!std::isfinite(position.GetX()) || !std::isfinite(position.GetY()) || !std::isfinite(position.GetZ()))
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::NonFinitePosition, ValidationToElementIndex(pointIndex), u8"Point position contains a non-finite value (NaN/Inf).");
            }
        }

        // 全属性チャンネルの論理サイズは要素数と常に一致しなければならない(必須指定の有無に関係なく検査)。
        {
            const size_t faceVertexCount = _faceVertexPoints.size();
            const auto checkChannelSize = [&](size_t channelSize, StringView message)
            {
                if (channelSize != faceVertexCount)
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::AttributeSizeMismatch, kInvalidMeshElementIndex, message);
                }
            };
            checkChannelSize(_faceVertexAttributes.normals.Size(), u8"FaceVertex normal channel size does not match faceVertex count.");
            checkChannelSize(_faceVertexAttributes.tangents.Size(), u8"FaceVertex tangent channel size does not match faceVertex count.");
            checkChannelSize(_faceVertexAttributes.bitangents.Size(), u8"FaceVertex bitangent channel size does not match faceVertex count.");
            for (const MeshAttributeChannel<MeshTexCoord2f>& channel : _faceVertexAttributes.texCoords)
                checkChannelSize(channel.Size(), u8"FaceVertex texCoord channel size does not match faceVertex count.");
            for (const MeshAttributeChannel<LinearColor>& channel : _faceVertexAttributes.colors)
                checkChannelSize(channel.Size(), u8"FaceVertex color channel size does not match faceVertex count.");
            if (_pointAttributes.sourceIndices.Size() != _pointPositions.size())
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::AttributeSizeMismatch, kInvalidMeshElementIndex, u8"Point source-index channel size does not match point count.");
            }
        }

        // モーフターゲット: デルタチャンネルの論理サイズ = 要素数、設定済みデルタは有限。
        for (size_t targetIndex = 0; targetIndex < _morphTargets.size(); ++targetIndex)
        {
            const MeshMorphTarget& target = _morphTargets[targetIndex];
            const uint32_t elementIndex = ValidationToElementIndex(targetIndex);
            if (target.pointDeltas.Size() != _pointPositions.size() || target.faceVertexNormalDeltas.Size() != _faceVertexPoints.size())
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidMorphTarget, elementIndex, u8"Morph target delta channel size does not match element count.");
                continue;
            }
            const auto checkFinite = [&](const MeshAttributeChannel<Vector3f>& channel, StringView message)
            {
                const zen::Span<const Vector3f> values = channel.Values();
                const zen::Span<const uint8_t> written = channel.WrittenMask();
                for (size_t i = 0; i < values.size(); ++i)
                {
                    if (written[i] == 0)
                        continue;
                    const Vector3f& v = values[i];
                    if (!std::isfinite(v.GetX()) || !std::isfinite(v.GetY()) || !std::isfinite(v.GetZ()))
                    {
                        isValid = false;
                        AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidMorphTarget, elementIndex, message);
                        return;
                    }
                }
            };
            checkFinite(target.pointDeltas, u8"Morph target point delta contains a non-finite value.");
            checkFinite(target.faceVertexNormalDeltas, u8"Morph target normal delta contains a non-finite value.");
        }

        // 任意属性: セットの論理要素数 = 要素数、実体化済みチャンネルのバイト数 = stride × 要素数。
        for (size_t kindIndex = 0; kindIndex < static_cast<size_t>(MeshElementKind::Count); ++kindIndex)
        {
            const MeshElementKind kind = static_cast<MeshElementKind>(kindIndex);
            const MeshAttributeSet& set = _customAttributes[kindIndex];
            const size_t elementCount = GetElementCount(kind);
            if (set.ElementCount() != elementCount)
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidCustomAttribute, kInvalidMeshElementIndex, u8"Custom attribute set element count does not match element count.");
                continue;
            }
            for (size_t channelIndex = 0; channelIndex < set.ChannelCount(); ++channelIndex)
            {
                const MeshAttributeSet::Channel& channel = set.GetChannel(static_cast<uint32_t>(channelIndex));
                if (channel.Stride() == 0
                    || (channel.HasStorage() && (channel.written.size() != elementCount || channel.values.size() != elementCount * channel.Stride())))
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidCustomAttribute, ValidationToElementIndex(channelIndex), u8"Custom attribute channel storage does not match element count or has an invalid type.");
                }
            }
        }

        // スキン: skin joint を持つなら全 point のウェイトを検査する(joint 範囲・有限・非負・合計 > 0)。
        // skin joint が無いのにウェイトだけ設定されているのは呼び出し側のバグとしてエラーにする。
        if (_pointAttributes.skinWeights.Size() != _pointPositions.size())
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::AttributeSizeMismatch, kInvalidMeshElementIndex, u8"Point skin-weight channel size does not match point count.");
        }
        else if (_skinJoints.empty())
        {
            if (_pointAttributes.skinWeights.HasAnyValues())
            {
                for (size_t pointIndex = 0; pointIndex < _pointPositions.size(); ++pointIndex)
                {
                    if (_pointAttributes.skinWeights.Has(pointIndex))
                    {
                        isValid = false;
                        AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidSkinWeight, ValidationToElementIndex(pointIndex), u8"Point has skin weights but the mesh has no skin joints.");
                        break;
                    }
                }
            }
        }
        else
        {
            for (size_t pointIndex = 0; pointIndex < _pointPositions.size(); ++pointIndex)
            {
                const uint32_t elementIndex = ValidationToElementIndex(pointIndex);
                if (!_pointAttributes.skinWeights.Has(pointIndex))
                {
                    AddIssue(outIssues, MeshValidationSeverity::Warning, MeshValidationCode::MissingSkinWeight, elementIndex, u8"Point has no skin weights; cook binds it fully to skin joint 0.");
                    continue;
                }
                const MeshPointSkinWeights& weights = _pointAttributes.skinWeights.Get(pointIndex);
                if (weights.influenceCount == 0 || weights.influenceCount > kMaxMeshSkinInfluences)
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidSkinWeight, elementIndex, u8"Point skin influence count is 0 or exceeds the maximum.");
                    continue;
                }
                float total = 0.0f;
                bool ok = true;
                for (uint32_t i = 0; i < weights.influenceCount; ++i)
                {
                    const float w = weights.weights[i];
                    if (!ValidationIsValidIndex(weights.joints[i], _skinJoints.size()) || !std::isfinite(w) || w < 0.0f)
                    {
                        ok = false;
                        break;
                    }
                    total += w;
                }
                if (!ok || total <= 0.0f)
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidSkinWeight, elementIndex, u8"Point skin weights reference an invalid joint, are non-finite/negative, or sum to zero.");
                }
            }
        }

        for (size_t polygonIndex = 0; polygonIndex < _polygons.size(); ++polygonIndex)
        {
            const MeshPolygon& polygon = _polygons[polygonIndex];
            uint32_t elementIndex = ValidationToElementIndex(polygonIndex);

            if (polygon.faceVertexCount < 3)
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::PolygonTooSmall, elementIndex, u8"Polygon has fewer than 3 faceVertices.");
            }

            if (!ValidationIsValidIndex(polygon.firstFaceVertex.GetValue(), _faceVertexPoints.size()) || polygon.firstFaceVertex.GetValue() + polygon.faceVertexCount > _faceVertexPoints.size())
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidFaceVertex, elementIndex, u8"Polygon faceVertex range is outside the faceVertex array.");
            }

            if (polygon.polygonGroup.IsValid() && !ValidationIsValidIndex(polygon.polygonGroup.GetValue(), _polygonGroups.size()))
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidPolygonGroup, elementIndex, u8"Polygon references an invalid polygon group.");
            }

            if (options.warnDegeneratePolygons && polygon.faceVertexCount >= 3 && ValidationIsValidIndex(polygon.firstFaceVertex.GetValue(), _faceVertexPoints.size()) && polygon.firstFaceVertex.GetValue() + polygon.faceVertexCount <= _faceVertexPoints.size())
            {
                for (uint32_t a = 0; a < polygon.faceVertexCount; ++a)
                {
                    for (uint32_t b = a + 1; b < polygon.faceVertexCount; ++b)
                    {
                        if (_faceVertexPoints[polygon.firstFaceVertex.GetValue() + a] == _faceVertexPoints[polygon.firstFaceVertex.GetValue() + b])
                        {
                            AddIssue(outIssues, MeshValidationSeverity::Warning, MeshValidationCode::DegeneratePolygon, elementIndex, u8"Polygon references the same point more than once.");
                            a = polygon.faceVertexCount;
                            break;
                        }
                    }
                }
            }
        }

        for (size_t faceVertexIndex = 0; faceVertexIndex < _faceVertexPoints.size(); ++faceVertexIndex)
        {
            MeshPointId point = _faceVertexPoints[faceVertexIndex];
            if (!ValidationIsValidIndex(point.GetValue(), _pointPositions.size()))
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidPoint, ValidationToElementIndex(faceVertexIndex), u8"FaceVertex references an invalid point.");
            }
        }

        for (size_t edgeIndex = 0; edgeIndex < _edges.size(); ++edgeIndex)
        {
            const MeshEdge& edge = _edges[edgeIndex];
            uint32_t elementIndex = ValidationToElementIndex(edgeIndex);

            if (!ValidationIsValidIndex(edge.point0.GetValue(), _pointPositions.size()) || !ValidationIsValidIndex(edge.point1.GetValue(), _pointPositions.size()))
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidEdge, elementIndex, u8"Edge references an invalid point.");
            }

            if (edgeIndex < _edgeConnectivity.size())
            {
                const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeIndex];
                if (conn.firstFaceVertex + conn.faceVertexCount > _faceVertexRefsByEdge.size())
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidEdge, elementIndex, u8"Edge connected-faceVertex range is outside the edge reference array.");
                }
                if (conn.firstPolygon + conn.polygonCount > _polygonRefsByEdge.size())
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidEdge, elementIndex, u8"Edge connected-polygon range is outside the polygon reference array.");
                }
            }
        }

        if (_edges.size() != _edgeConnectivity.size())
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidConnectivity, kInvalidMeshElementIndex, u8"Edge connectivity count does not match edge count.");
        }

        if (_pointConnectivity.size() != _pointPositions.size())
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidConnectivity, kInvalidMeshElementIndex, u8"Point connectivity count does not match point count.");
        }

        for (size_t pointIndex = 0; pointIndex < _pointConnectivity.size(); ++pointIndex)
        {
            const MeshPointConnectivity& connectivity = _pointConnectivity[pointIndex];
            if (connectivity.firstConnectedFaceVertex + connectivity.connectedFaceVertexCount > _faceVertexRefsByPoint.size())
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidConnectivity, ValidationToElementIndex(pointIndex), u8"Point connected-faceVertex range is outside the point reference array.");
            }
        }

        if (options.requireFaceVertexNormals && !IsCompleteFaceVertexChannel(_faceVertexAttributes.normals, _faceVertexPoints.size()))
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::MissingRequiredAttribute, kInvalidMeshElementIndex, u8"FaceVertex normal channel is incomplete or has mismatched size.");
        }

        if (options.requireTexCoord0 && !IsCompleteFaceVertexChannel(_faceVertexAttributes.texCoords[0], _faceVertexPoints.size()))
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::MissingRequiredAttribute, kInvalidMeshElementIndex, u8"TexCoord0 channel is incomplete or has mismatched size.");
        }

        return isValid;
    }
}
