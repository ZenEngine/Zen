#include <ZnEngine/Debug/CollisionDebugDraw.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnMeshCook/RenderMesh.h>
#include <algorithm>
#include <cfloat>

namespace zen
{
	namespace
	{
		// これを超える complex(トライメッシュ)はエッジ描画せず bounds ボックスに落とす
		// (Sponza 級で数十万線分を DebugDraw に積まないための上限)。
		constexpr size_t kMaxWireTriangles{ 20000 };

		[[nodiscard]] Vector3f TransformPoint(const WorldTransform& transform, float x, float y, float z)
		{
			const Vector3f scaled{ x * transform.scale.GetX(), y * transform.scale.GetY(),
				z * transform.scale.GetZ() };
			return transform.translation + transform.rotation.RotateVector(scaled);
		}

		// コリジョン形状はメッシュ表面と同一深度に張り付く(凸包/トライメッシュとも)ため、
		// 深度テストありだと z-fight で消える。可視化は常に手前(depthTest=false)で描く。
		constexpr bool kDepthTest{ false };

		void DrawTriangleEdges(DebugDrawQueue& draw, const Vector3f& a, const Vector3f& b, const Vector3f& c,
			const LinearColor& color)
		{
			draw.Line(a, b, color, 0.0f, kDepthTest);
			draw.Line(b, c, color, 0.0f, kDepthTest);
			draw.Line(c, a, color, 0.0f, kDepthTest);
		}
	}

	void DrawCollisionHullWires(DebugDrawQueue& draw, const Span<const float> pointsXyz,
		const Span<const uint32_t> hullPointCounts, const Span<const uint32_t> indices,
		const Span<const uint32_t> hullIndexCounts, const WorldTransform& transform,
		const LinearColor& color)
	{
		uint32_t pointOffset{ 0 };
		uint32_t indexOffset{ 0 };
		for (size_t h = 0; h < hullPointCounts.size(); ++h)
		{
			const uint32_t pointCount{ hullPointCounts[h] };
			const uint32_t indexCount{ h < hullIndexCounts.size() ? hullIndexCounts[h] : 0 };
			if ((static_cast<size_t>(pointOffset) + pointCount) * 3 > pointsXyz.size())
			{
				return; // カウントと点列の不整合(壊れた入力)は以降を捨てる=fail-soft
			}
			const float* base{ pointsXyz.data() + static_cast<size_t>(pointOffset) * 3 };
			if (indexCount == 0 && pointCount > 0)
			{
				// index 無しハルは AABB ボックス代替(cooked 経路と同じ)。
				Vector3f mn{ FLT_MAX, FLT_MAX, FLT_MAX };
				Vector3f mx{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
				for (uint32_t p = 0; p < pointCount; ++p)
				{
					const float* xyz{ base + static_cast<size_t>(p) * 3 };
					mn = Vector3f{ (std::min)(mn.GetX(), xyz[0]), (std::min)(mn.GetY(), xyz[1]),
						(std::min)(mn.GetZ(), xyz[2]) };
					mx = Vector3f{ (std::max)(mx.GetX(), xyz[0]), (std::max)(mx.GetY(), xyz[1]),
						(std::max)(mx.GetZ(), xyz[2]) };
				}
				const Vector3f mid{ (mn.GetX() + mx.GetX()) * 0.5f, (mn.GetY() + mx.GetY()) * 0.5f,
					(mn.GetZ() + mx.GetZ()) * 0.5f };
				draw.Box(TransformPoint(transform, mid.GetX(), mid.GetY(), mid.GetZ()),
					Vector3f{ (mx.GetX() - mn.GetX()) * 0.5f * transform.scale.GetX(),
						(mx.GetY() - mn.GetY()) * 0.5f * transform.scale.GetY(),
						(mx.GetZ() - mn.GetZ()) * 0.5f * transform.scale.GetZ() },
					transform.rotation, color, 0.0f, kDepthTest);
			}
			for (uint32_t i = 0; i + 2 < indexCount; i += 3)
			{
				const size_t at{ static_cast<size_t>(indexOffset) + i };
				if (at + 2 >= indices.size())
				{
					break;
				}
				const uint32_t i0{ indices[at] };
				const uint32_t i1{ indices[at + 1] };
				const uint32_t i2{ indices[at + 2] };
				if (i0 >= pointCount || i1 >= pointCount || i2 >= pointCount)
				{
					continue; // ハルローカル index の範囲外はスキップ
				}
				const float* p0{ base + static_cast<size_t>(i0) * 3 };
				const float* p1{ base + static_cast<size_t>(i1) * 3 };
				const float* p2{ base + static_cast<size_t>(i2) * 3 };
				DrawTriangleEdges(draw,
					TransformPoint(transform, p0[0], p0[1], p0[2]),
					TransformPoint(transform, p1[0], p1[1], p1[2]),
					TransformPoint(transform, p2[0], p2[1], p2[2]), color);
			}
			pointOffset += pointCount;
			indexOffset += indexCount;
		}
	}

	void DrawStaticMeshCollision(DebugDrawQueue& draw, const ResStaticMesh& mesh, const WorldTransform& transform,
		const LinearColor& hullColor, const LinearColor& trimeshColor)
	{
		const RenderMeshView* view{ mesh.MeshData() };
		if (view == nullptr)
		{
			return;
		}

		// simple(cooked 凸包)。三角形はハルローカル index(範囲外は黙ってスキップ=fail-soft)。
		if (!view->collisionHulls.empty() && !view->collisionHullPoints.empty())
		{
			for (const CollisionHullRange& hull : view->collisionHulls)
			{
				// 旧形式(index 未保存)のハルは点群の AABB で代替表示する(何も出ないより
				// 「ハルがある」ことが分かる方が良い。再 Generate で三角形ワイヤになる)。
				if (hull.indexCount == 0 && hull.pointCount > 0)
				{
					Vector3f mn{ FLT_MAX, FLT_MAX, FLT_MAX };
					Vector3f mx{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					for (uint32_t p = 0; p < hull.pointCount; ++p)
					{
						const size_t index{ static_cast<size_t>(hull.pointOffset) + p };
						if (index >= view->collisionHullPoints.size())
						{
							break;
						}
						const CollisionHullPoint& point{ view->collisionHullPoints[index] };
						mn = Vector3f{ (std::min)(mn.GetX(), point.x), (std::min)(mn.GetY(), point.y),
							(std::min)(mn.GetZ(), point.z) };
						mx = Vector3f{ (std::max)(mx.GetX(), point.x), (std::max)(mx.GetY(), point.y),
							(std::max)(mx.GetZ(), point.z) };
					}
					const Vector3f mid{ (mn.GetX() + mx.GetX()) * 0.5f, (mn.GetY() + mx.GetY()) * 0.5f,
						(mn.GetZ() + mx.GetZ()) * 0.5f };
					draw.Box(TransformPoint(transform, mid.GetX(), mid.GetY(), mid.GetZ()),
						Vector3f{ (mx.GetX() - mn.GetX()) * 0.5f * transform.scale.GetX(),
							(mx.GetY() - mn.GetY()) * 0.5f * transform.scale.GetY(),
							(mx.GetZ() - mn.GetZ()) * 0.5f * transform.scale.GetZ() },
						transform.rotation, hullColor, 0.0f, kDepthTest);
					continue;
				}
				for (uint32_t i = 0; i + 2 < hull.indexCount; i += 3)
				{
					const size_t base{ static_cast<size_t>(hull.indexOffset) + i };
					if (base + 2 >= view->collisionHullIndices.size())
					{
						break;
					}
					const uint32_t i0{ hull.pointOffset + view->collisionHullIndices[base] };
					const uint32_t i1{ hull.pointOffset + view->collisionHullIndices[base + 1] };
					const uint32_t i2{ hull.pointOffset + view->collisionHullIndices[base + 2] };
					if (i0 >= view->collisionHullPoints.size() || i1 >= view->collisionHullPoints.size()
						|| i2 >= view->collisionHullPoints.size())
					{
						continue;
					}
					const CollisionHullPoint& p0{ view->collisionHullPoints[i0] };
					const CollisionHullPoint& p1{ view->collisionHullPoints[i1] };
					const CollisionHullPoint& p2{ view->collisionHullPoints[i2] };
					DrawTriangleEdges(draw,
						TransformPoint(transform, p0.x, p0.y, p0.z),
						TransformPoint(transform, p1.x, p1.y, p1.z),
						TransformPoint(transform, p2.x, p2.y, p2.z), hullColor);
				}
			}
			return;
		}

		// complex(トライメッシュ)はアセット明示 opt-in(Use Complex As Simple)のときだけ当たる=
		// そのときだけ描く。未設定メッシュはコリジョン無し(何も描かない)。
		if ((view->collisionFlags & kCollisionFlagUseComplexAsSimple) == 0)
		{
			return;
		}
		// cook が焼いた complex 専用トライメッシュを描く(レンダー頂点は GPU 化後に evict されるため
		// 使わない=物理が当てている形状そのものを描く)。
		if (!view->complexPositions.empty()
			&& view->complexIndices.size() / 3 <= kMaxWireTriangles)
		{
			for (size_t i = 0; i + 2 < view->complexIndices.size(); i += 3)
			{
				const uint32_t i0{ view->complexIndices[i] };
				const uint32_t i1{ view->complexIndices[i + 1] };
				const uint32_t i2{ view->complexIndices[i + 2] };
				if (i0 >= view->complexPositions.size() || i1 >= view->complexPositions.size()
					|| i2 >= view->complexPositions.size())
				{
					continue;
				}
				const CollisionHullPoint& p0{ view->complexPositions[i0] };
				const CollisionHullPoint& p1{ view->complexPositions[i1] };
				const CollisionHullPoint& p2{ view->complexPositions[i2] };
				DrawTriangleEdges(draw,
					TransformPoint(transform, p0.x, p0.y, p0.z),
					TransformPoint(transform, p1.x, p1.y, p1.z),
					TransformPoint(transform, p2.x, p2.y, p2.z), trimeshColor);
			}
			return;
		}

		// 大きすぎる complex は bounds ボックスで代替(スケールは半辺へ焼き込み)。
		const Vector3f mid{
			(view->boundsMin.GetX() + view->boundsMax.GetX()) * 0.5f,
			(view->boundsMin.GetY() + view->boundsMax.GetY()) * 0.5f,
			(view->boundsMin.GetZ() + view->boundsMax.GetZ()) * 0.5f };
		const Vector3f half{
			(view->boundsMax.GetX() - view->boundsMin.GetX()) * 0.5f * transform.scale.GetX(),
			(view->boundsMax.GetY() - view->boundsMin.GetY()) * 0.5f * transform.scale.GetY(),
			(view->boundsMax.GetZ() - view->boundsMin.GetZ()) * 0.5f * transform.scale.GetZ() };
		draw.Box(TransformPoint(transform, mid.GetX(), mid.GetY(), mid.GetZ()), half,
			transform.rotation, trimeshColor, 0.0f, kDepthTest);
	}
}
