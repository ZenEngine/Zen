#include <ZnMesh/MeshDescriptor.h>

#include <ZnCore/AssertionMacros.h>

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

        void AddIssue(std::vector<MeshValidationIssue>* issues, MeshValidationSeverity severity, MeshValidationCode code, uint32_t elementIndex, std::string_view message)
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

        for (size_t polygonIndex = 0; polygonIndex < _polygons.size(); ++polygonIndex)
        {
            const MeshPolygon& polygon = _polygons[polygonIndex];
            uint32_t elementIndex = ValidationToElementIndex(polygonIndex);

            if (polygon.faceVertexCount < 3)
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::PolygonTooSmall, elementIndex, "Polygon has fewer than 3 faceVertices.");
            }

            if (!ValidationIsValidIndex(polygon.firstFaceVertex.GetValue(), _faceVertexPoints.size()) || polygon.firstFaceVertex.GetValue() + polygon.faceVertexCount > _faceVertexPoints.size())
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidFaceVertex, elementIndex, "Polygon faceVertex range is outside the faceVertex array.");
            }

            if (polygon.polygonGroup.IsValid() && !ValidationIsValidIndex(polygon.polygonGroup.GetValue(), _polygonGroups.size()))
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidPolygonGroup, elementIndex, "Polygon references an invalid polygon group.");
            }

            if (options.warnDegeneratePolygons && polygon.faceVertexCount >= 3 && ValidationIsValidIndex(polygon.firstFaceVertex.GetValue(), _faceVertexPoints.size()) && polygon.firstFaceVertex.GetValue() + polygon.faceVertexCount <= _faceVertexPoints.size())
            {
                for (uint32_t a = 0; a < polygon.faceVertexCount; ++a)
                {
                    for (uint32_t b = a + 1; b < polygon.faceVertexCount; ++b)
                    {
                        if (_faceVertexPoints[polygon.firstFaceVertex.GetValue() + a] == _faceVertexPoints[polygon.firstFaceVertex.GetValue() + b])
                        {
                            AddIssue(outIssues, MeshValidationSeverity::Warning, MeshValidationCode::DegeneratePolygon, elementIndex, "Polygon references the same point more than once.");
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
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidPoint, ValidationToElementIndex(faceVertexIndex), "FaceVertex references an invalid point.");
            }
        }

        for (size_t edgeIndex = 0; edgeIndex < _edges.size(); ++edgeIndex)
        {
            const MeshEdge& edge = _edges[edgeIndex];
            uint32_t elementIndex = ValidationToElementIndex(edgeIndex);

            if (!ValidationIsValidIndex(edge.point0.GetValue(), _pointPositions.size()) || !ValidationIsValidIndex(edge.point1.GetValue(), _pointPositions.size()))
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidEdge, elementIndex, "Edge references an invalid point.");
            }

            if (edgeIndex < _edgeConnectivity.size())
            {
                const MeshEdgeConnectivity& conn = _edgeConnectivity[edgeIndex];
                if (conn.firstFaceVertex + conn.faceVertexCount > _faceVertexRefsByEdge.size())
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidEdge, elementIndex, "Edge connected-faceVertex range is outside the edge reference array.");
                }
                if (conn.firstPolygon + conn.polygonCount > _polygonRefsByEdge.size())
                {
                    isValid = false;
                    AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidEdge, elementIndex, "Edge connected-polygon range is outside the polygon reference array.");
                }
            }
        }

        if (_edges.size() != _edgeConnectivity.size())
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidConnectivity, kInvalidMeshElementIndex, "Edge connectivity count does not match edge count.");
        }

        if (_pointConnectivity.size() != _pointPositions.size())
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidConnectivity, kInvalidMeshElementIndex, "Point connectivity count does not match point count.");
        }

        for (size_t pointIndex = 0; pointIndex < _pointConnectivity.size(); ++pointIndex)
        {
            const MeshPointConnectivity& connectivity = _pointConnectivity[pointIndex];
            if (connectivity.firstConnectedFaceVertex + connectivity.connectedFaceVertexCount > _faceVertexRefsByPoint.size())
            {
                isValid = false;
                AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::InvalidConnectivity, ValidationToElementIndex(pointIndex), "Point connected-faceVertex range is outside the point reference array.");
            }
        }

        if (options.requireFaceVertexNormals && !IsCompleteFaceVertexChannel(_faceVertexAttributes.normals, _faceVertexPoints.size()))
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::MissingRequiredAttribute, kInvalidMeshElementIndex, "FaceVertex normal channel is incomplete or has mismatched size.");
        }

        if (options.requireTexCoord0 && !IsCompleteFaceVertexChannel(_faceVertexAttributes.texCoords[0], _faceVertexPoints.size()))
        {
            isValid = false;
            AddIssue(outIssues, MeshValidationSeverity::Error, MeshValidationCode::MissingRequiredAttribute, kInvalidMeshElementIndex, "TexCoord0 channel is incomplete or has mismatched size.");
        }

        return isValid;
    }
}
