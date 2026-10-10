#include <ZnNavigation/NavGeometry.h>

#include <algorithm>

namespace zen::nav
{
	uint32_t NavGeometry::AddVertex(const Vector3f& position)
	{
		const uint32_t index{ static_cast<uint32_t>(_vertices.Num() / 3) };
		_vertices.Add(position.GetX());
		_vertices.Add(position.GetY());
		_vertices.Add(position.GetZ());
		_boundsMin = Vector3f{ (std::min)(_boundsMin.GetX(), position.GetX()), (std::min)(_boundsMin.GetY(), position.GetY()),
			(std::min)(_boundsMin.GetZ(), position.GetZ()) };
		_boundsMax = Vector3f{ (std::max)(_boundsMax.GetX(), position.GetX()), (std::max)(_boundsMax.GetY(), position.GetY()),
			(std::max)(_boundsMax.GetZ(), position.GetZ()) };
		return index;
	}

	void NavGeometry::AddTriangle(const uint32_t a, const uint32_t b, const uint32_t c, const NavAreaId area)
	{
		_indices.Add(static_cast<int32_t>(a));
		_indices.Add(static_cast<int32_t>(b));
		_indices.Add(static_cast<int32_t>(c));
		_areas.Add(area);
	}

	void NavGeometry::AddTriangles(const Span<const Vector3f> vertices, const Span<const uint32_t> indices, const NavAreaId area)
	{
		const uint32_t base{ static_cast<uint32_t>(_vertices.Num() / 3) };
		for (const Vector3f& vertex : vertices)
		{
			(void)AddVertex(vertex);
		}
		for (size_t i{ 0 }; i + 2 < indices.size(); i += 3)
		{
			AddTriangle(base + indices[i], base + indices[i + 1], base + indices[i + 2], area);
		}
	}

	void NavGeometry::AddHeightGrid(const Vector3f& origin, const float spacing, const uint32_t columns, const uint32_t rows,
		const Span<const float> heights, const NavAreaId area, const float holeHeight)
	{
		if (columns < 2 || rows < 2 || heights.size() < static_cast<size_t>(columns) * rows)
		{
			return;
		}
		// 頂点は穴のマスにしか使われない点も含めて全部足す(索引の計算を単純にする。穴の点の高さは原点の高さにしておく)。
		const uint32_t base{ static_cast<uint32_t>(_vertices.Num() / 3) };
		for (uint32_t row{ 0 }; row < rows; ++row)
		{
			for (uint32_t column{ 0 }; column < columns; ++column)
			{
				const float h{ heights[static_cast<size_t>(row) * columns + column] };
				const float y{ h >= holeHeight ? 0.0f : h };
				(void)AddVertex(Vector3f{ origin.GetX() + static_cast<float>(column) * spacing, origin.GetY() + y,
					origin.GetZ() + static_cast<float>(row) * spacing });
			}
		}
		for (uint32_t row{ 0 }; row + 1 < rows; ++row)
		{
			for (uint32_t column{ 0 }; column + 1 < columns; ++column)
			{
				const uint32_t i00{ row * columns + column };
				const uint32_t i10{ i00 + 1 };
				const uint32_t i01{ i00 + columns };
				const uint32_t i11{ i01 + 1 };
				if (heights[i00] >= holeHeight || heights[i10] >= holeHeight || heights[i01] >= holeHeight || heights[i11] >= holeHeight)
				{
					continue; // 穴
				}
				// 対角 (x, z) → (x+1, z+1)。上から見て反時計回り(法線が +Y)。
				AddTriangle(base + i00, base + i11, base + i10, area);
				AddTriangle(base + i00, base + i01, base + i11, area);
			}
		}
	}

	void NavGeometry::AddBox(const Vector3f& center, const Vector3f& halfExtents, const NavAreaId area)
	{
		const float x0{ center.GetX() - halfExtents.GetX() };
		const float x1{ center.GetX() + halfExtents.GetX() };
		const float y0{ center.GetY() - halfExtents.GetY() };
		const float y1{ center.GetY() + halfExtents.GetY() };
		const float z0{ center.GetZ() - halfExtents.GetZ() };
		const float z1{ center.GetZ() + halfExtents.GetZ() };
		const uint32_t v[8]{
			AddVertex(Vector3f{ x0, y0, z0 }), AddVertex(Vector3f{ x1, y0, z0 }), AddVertex(Vector3f{ x1, y0, z1 }), AddVertex(Vector3f{ x0, y0, z1 }),
			AddVertex(Vector3f{ x0, y1, z0 }), AddVertex(Vector3f{ x1, y1, z0 }), AddVertex(Vector3f{ x1, y1, z1 }), AddVertex(Vector3f{ x0, y1, z1 }),
		};
		// 外向き(上から見て上面は反時計回り = 法線 +Y)。
		constexpr uint32_t kFaces[12][3]{
			{ 4, 7, 6 }, { 4, 6, 5 }, // 上
			{ 0, 1, 2 }, { 0, 2, 3 }, // 下
			{ 0, 4, 5 }, { 0, 5, 1 }, // −Z
			{ 3, 2, 6 }, { 3, 6, 7 }, // +Z
			{ 0, 3, 7 }, { 0, 7, 4 }, // −X
			{ 1, 5, 6 }, { 1, 6, 2 }, // +X
		};
		for (const auto& face : kFaces)
		{
			AddTriangle(v[face[0]], v[face[1]], v[face[2]], area);
		}
	}

	void NavGeometry::Clear() noexcept
	{
		_vertices.Reset();
		_indices.Reset();
		_areas.Reset();
		_links.Reset();
		_areaBoxes.Reset();
		_boundsMin = Vector3f{ 3.0e38f };
		_boundsMax = Vector3f{ -3.0e38f };
	}
}
