#include "AttributeResolve.h"

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector3.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <utility>

// 属性(法線・接線)のウェッジごとの取り直し(Docs/Design/MeshletCookQuality.md §18)。
// 元の面は一様格子(三角形の AABB で登録・圧縮した行の表)に入れ、問い合わせ点のセルから輪を広げて最近点を探す
// (輪の下限距離が暫定の最小以上になったら打ち切り。点が格子の外でも、箱への射影点からの距離は箱の中の点への距離の下限なので正しい)。
namespace zen
{
	// 単一ビルド(unity)で他の TU の無名名前空間の同名関数とぶつからないよう名前付きの名前空間に入れる。
	namespace wedge_resolve
	{
		constexpr uint32_t kGridMaxCellsPerAxis{ 64 };
		// 1 点標本(Point)の寄せ: 角から重心へ 15%(角の重み 0.9・他 0.05)。硬いエッジのどちら側かを角の三角形の内側で拾う。
		constexpr float kPointCornerWeight{ 0.9f };
		// 候補の元の面の向きの下限(出力の三角形の面法線との内積 > これ)。0.5 = 60° 以内。薄い板の裏に加え、出力の面と大きく傾いた元の面
		// (窓の脇の面・小さな段差の側面など)を拾わない。0(同じ半球)より 0.5 が単体比較で良かった(MeshletCookQuality.md §18.3)。
		constexpr float kFacingMinCos{ 0.5f };
		// 取り直した法線が元の頂点の法線からこの角度未満なら、元の頂点をそのまま使う(頂点を増やさない)。
		constexpr float kReuseCos{ 0.99984769f }; // cos(1°)
		// 溶接の角度を決める(EstimateWeldDegrees)。
		constexpr float kSplitMinCos{ 0.99984769f }; // 1° 未満の差は割れとみなさない(取り込みの丸め)
		constexpr float kWeldDegreesMin{ 25.0f };
		constexpr float kWeldDegreesMax{ 60.0f };
		constexpr float kWeldDegreesDefault{ 45.0f };
		constexpr size_t kWeldMinSplitPositions{ 16 };

		struct V3 final
		{
			float x, y, z;
		};
		[[nodiscard]] V3 Sub(const V3& a, const V3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		[[nodiscard]] V3 Add(const V3& a, const V3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		[[nodiscard]] V3 Scale(const V3& a, const float s) { return { a.x * s, a.y * s, a.z * s }; }
		[[nodiscard]] float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		[[nodiscard]] V3 Cross(const V3& a, const V3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		[[nodiscard]] float Length(const V3& a) { return std::sqrt(Dot(a, a)); }
		[[nodiscard]] float Axis(const V3& v, const uint32_t axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }
		[[nodiscard]] V3 PositionOf(const RenderMeshData& mesh, const uint32_t v)
		{
			const float* const p{ mesh.vertices[v].position };
			return { p[0], p[1], p[2] };
		}
		[[nodiscard]] V3 NormalOf(const RenderMeshData& mesh, const uint32_t v)
		{
			const float* const n{ mesh.vertices[v].normal };
			return { n[0], n[1], n[2] };
		}
		[[nodiscard]] V3 TangentOf(const RenderMeshData& mesh, const uint32_t v)
		{
			const float* const t{ mesh.vertices[v].tangent };
			return { t[0], t[1], t[2] };
		}
		// 単位化(長さが 0・非有限なら false)。正規化は Vector3f::TryNormalized(正典の API)に任せる。
		[[nodiscard]] bool TryNormalize(const V3& a, V3& out)
		{
			const std::optional<Vector3f> normalized{ Vector3f{ a.x, a.y, a.z }.TryNormalized() };
			if (!normalized.has_value())
			{
				return false;
			}
			out = { normalized->GetX(), normalized->GetY(), normalized->GetZ() };
			return true;
		}

		// 点 p から三角形 abc の最近点の距離の 2 乗と重心座標(a, b, c の重み)。Ericson「Real-Time Collision Detection」5.1.5 の領域判定。
		struct Closest final
		{
			float distanceSq{ FLT_MAX };
			float bary[3]{ 1.0f, 0.0f, 0.0f };
		};
		[[nodiscard]] Closest ClosestOnTriangle(const V3& p, const V3& a, const V3& b, const V3& c)
		{
			Closest out{};
			const auto finish = [&](const float u, const float v, const float w)
			{
				out.bary[0] = u;
				out.bary[1] = v;
				out.bary[2] = w;
				const V3 q{ Add(Add(Scale(a, u), Scale(b, v)), Scale(c, w)) };
				const V3 d{ Sub(p, q) };
				out.distanceSq = Dot(d, d);
				return out;
			};
			const V3 ab{ Sub(b, a) };
			const V3 ac{ Sub(c, a) };
			const V3 ap{ Sub(p, a) };
			const float d1{ Dot(ab, ap) };
			const float d2{ Dot(ac, ap) };
			if (d1 <= 0.0f && d2 <= 0.0f)
			{
				return finish(1.0f, 0.0f, 0.0f);
			}
			const V3 bp{ Sub(p, b) };
			const float d3{ Dot(ab, bp) };
			const float d4{ Dot(ac, bp) };
			if (d3 >= 0.0f && d4 <= d3)
			{
				return finish(0.0f, 1.0f, 0.0f);
			}
			const float vc{ d1 * d4 - d3 * d2 };
			if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
			{
				const float v{ d1 / (d1 - d3) };
				return finish(1.0f - v, v, 0.0f);
			}
			const V3 cp{ Sub(p, c) };
			const float d5{ Dot(ab, cp) };
			const float d6{ Dot(ac, cp) };
			if (d6 >= 0.0f && d5 <= d6)
			{
				return finish(0.0f, 0.0f, 1.0f);
			}
			const float vb{ d5 * d2 - d1 * d6 };
			if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
			{
				const float w{ d2 / (d2 - d6) };
				return finish(1.0f - w, 0.0f, w);
			}
			const float va{ d3 * d6 - d5 * d4 };
			if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
			{
				const float w{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) };
				return finish(0.0f, 1.0f - w, w);
			}
			const float denom{ 1.0f / (va + vb + vc) };
			const float v{ vb * denom };
			const float w{ vc * denom };
			return finish(1.0f - v - w, v, w);
		}

		// 三角形の一様格子(最近点の問い合わせ)。面法線で向きを絞れる。
		class FacingTriangleGrid final
		{
		public:
			struct Hit final
			{
				uint32_t triangle{ UINT32_MAX }; // 登録順の三角形番号(UINT32_MAX = 見つからない)
				float bary[3]{ 1.0f, 0.0f, 0.0f };
			};

			FacingTriangleGrid(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
			{
				const size_t triangleCount{ indices.size() / 3 };
				_triangles.resize(triangleCount);
				V3 lo{ FLT_MAX, FLT_MAX, FLT_MAX };
				V3 hi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
				for (size_t t = 0; t < triangleCount; ++t)
				{
					Triangle& tri{ _triangles[t] };
					for (uint32_t k = 0; k < 3; ++k)
					{
						tri.v[k] = PositionOf(mesh, indices[t * 3 + k]);
						lo = { std::min(lo.x, tri.v[k].x), std::min(lo.y, tri.v[k].y), std::min(lo.z, tri.v[k].z) };
						hi = { std::max(hi.x, tri.v[k].x), std::max(hi.y, tri.v[k].y), std::max(hi.z, tri.v[k].z) };
					}
					V3 n{};
					tri.facing = TryNormalize(Cross(Sub(tri.v[1], tri.v[0]), Sub(tri.v[2], tri.v[0])), n);
					tri.normal = tri.facing ? n : V3{ 0.0f, 0.0f, 0.0f };
				}
				if (triangleCount == 0)
				{
					return;
				}
				_lo = lo;
				const V3 extent{ Sub(hi, lo) };
				const float longest{ std::max(std::max(extent.x, extent.y), extent.z) };
				const uint32_t cellsPerAxis{ std::clamp<uint32_t>(static_cast<uint32_t>(2.0 * std::cbrt(static_cast<double>(triangleCount))), 1u,
					kGridMaxCellsPerAxis) };
				_cell = longest > 0.0f ? longest / static_cast<float>(cellsPerAxis) : 1.0f;
				for (uint32_t axis = 0; axis < 3; ++axis)
				{
					_dims[axis] = std::clamp<uint32_t>(static_cast<uint32_t>(Axis(extent, axis) / _cell) + 1u, 1u, kGridMaxCellsPerAxis);
				}
				const size_t cellCount{ static_cast<size_t>(_dims[0]) * _dims[1] * _dims[2] };
				// 2 回走査で圧縮した行の表(セル → 三角形)を作る(セルごとの std::vector を作らない)。
				_cellStart.assign(cellCount + 1, 0);
				const auto forEachCell = [&](const Triangle& tri, const auto& visit)
				{
					uint32_t c0[3], c1[3];
					for (uint32_t axis = 0; axis < 3; ++axis)
					{
						const float a{ std::min(std::min(Axis(tri.v[0], axis), Axis(tri.v[1], axis)), Axis(tri.v[2], axis)) };
						const float b{ std::max(std::max(Axis(tri.v[0], axis), Axis(tri.v[1], axis)), Axis(tri.v[2], axis)) };
						c0[axis] = CellOf(a - Axis(_lo, axis), _dims[axis]);
						c1[axis] = CellOf(b - Axis(_lo, axis), _dims[axis]);
					}
					for (uint32_t z = c0[2]; z <= c1[2]; ++z)
					{
						for (uint32_t y = c0[1]; y <= c1[1]; ++y)
						{
							for (uint32_t x = c0[0]; x <= c1[0]; ++x)
							{
								visit(Index(x, y, z));
							}
						}
					}
				};
				for (const Triangle& tri : _triangles)
				{
					forEachCell(tri, [&](const size_t cell) { ++_cellStart[cell + 1]; });
				}
				for (size_t c = 0; c < cellCount; ++c)
				{
					_cellStart[c + 1] += _cellStart[c];
				}
				_cellTriangles.resize(_cellStart[cellCount]);
				std::vector<uint32_t> cursor(_cellStart.begin(), _cellStart.end() - 1);
				for (uint32_t t = 0; t < static_cast<uint32_t>(_triangles.size()); ++t)
				{
					forEachCell(_triangles[t], [&](const size_t cell) { _cellTriangles[cursor[cell]++] = t; });
				}
			}

			[[nodiscard]] bool Empty() const { return _triangles.empty(); }
			[[nodiscard]] const V3& NormalOfTriangle(const uint32_t t) const { return _triangles[t].normal; }

			// p の最近点。facing が非 null なら面法線と facing の内積が正の三角形だけを候補にする(退化した三角形は候補にしない)。
			[[nodiscard]] Hit Nearest(const V3& p, const V3* const facing) const
			{
				Hit hit{};
				if (_triangles.empty())
				{
					return hit;
				}
				const V3 rel{ Sub(p, _lo) };
				const int32_t cx{ static_cast<int32_t>(CellOf(rel.x, _dims[0])) };
				const int32_t cy{ static_cast<int32_t>(CellOf(rel.y, _dims[1])) };
				const int32_t cz{ static_cast<int32_t>(CellOf(rel.z, _dims[2])) };
				float best{ FLT_MAX };
				const int32_t maxRing{ static_cast<int32_t>(std::max(std::max(_dims[0], _dims[1]), _dims[2])) };
				for (int32_t ring = 0; ring <= maxRing; ++ring)
				{
					if (ring > 0)
					{
						const float lower{ static_cast<float>(ring - 1) * _cell };
						if (lower * lower >= best)
						{
							break;
						}
					}
					for (int32_t z = cz - ring; z <= cz + ring; ++z)
					{
						for (int32_t y = cy - ring; y <= cy + ring; ++y)
						{
							for (int32_t x = cx - ring; x <= cx + ring; ++x)
							{
								const bool onRing{ std::max(std::max(std::abs(x - cx), std::abs(y - cy)), std::abs(z - cz)) == ring };
								if (!onRing || x < 0 || y < 0 || z < 0 || x >= static_cast<int32_t>(_dims[0])
									|| y >= static_cast<int32_t>(_dims[1]) || z >= static_cast<int32_t>(_dims[2]))
								{
									continue;
								}
								const size_t cell{ Index(static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z)) };
								for (uint32_t i = _cellStart[cell]; i < _cellStart[cell + 1]; ++i)
								{
									const uint32_t t{ _cellTriangles[i] };
									const Triangle& tri{ _triangles[t] };
									if (facing != nullptr && (!tri.facing || Dot(tri.normal, *facing) <= kFacingMinCos))
									{
										continue;
									}
									const Closest closest{ ClosestOnTriangle(p, tri.v[0], tri.v[1], tri.v[2]) };
									// 同じ距離は小さい番号を採る(セルの走査順に依らず決定的)。
									if (closest.distanceSq < best || (closest.distanceSq == best && t < hit.triangle))
									{
										best = closest.distanceSq;
										hit.triangle = t;
										hit.bary[0] = closest.bary[0];
										hit.bary[1] = closest.bary[1];
										hit.bary[2] = closest.bary[2];
									}
								}
							}
						}
					}
				}
				return hit;
			}

		private:
			struct Triangle final
			{
				V3 v[3];
				V3 normal;
				bool facing;
			};
			[[nodiscard]] uint32_t CellOf(const float rel, const uint32_t dim) const
			{
				const float f{ rel / _cell };
				if (!(f > 0.0f))
				{
					return 0u;
				}
				return std::min(static_cast<uint32_t>(std::min(f, 1.0e9f)), dim - 1u);
			}
			[[nodiscard]] size_t Index(const uint32_t x, const uint32_t y, const uint32_t z) const
			{
				return (static_cast<size_t>(z) * _dims[1] + y) * _dims[0] + x;
			}
			std::vector<Triangle> _triangles{};
			std::vector<uint32_t> _cellStart{};
			std::vector<uint32_t> _cellTriangles{};
			V3 _lo{ 0.0f, 0.0f, 0.0f };
			float _cell{ 1.0f };
			uint32_t _dims[3]{ 1u, 1u, 1u };
		};

		// 接線を法線に直交化した単位ベクトル。退化したら fallback(元の接線)を直交化、それも退化したら法線と最も揃わない軸から作る。
		[[nodiscard]] V3 OrthonormalTangent(const V3& n, const V3& tangent, const V3& fallback)
		{
			V3 out{};
			// 長さ 1e-3 未満(接線と法線の角度が約 0.06° 未満)は桁落ちで直交にならない = 退化として扱う(頂点を動かす簡約と同じ判定)。
			const auto tryOrtho = [&](const V3& t)
			{
				const V3 o{ Sub(t, Scale(n, Dot(t, n))) };
				const float length{ Length(o) };
				return length > 1.0e-3f * std::max(Length(t), 1.0e-20f) && TryNormalize(o, out);
			};
			if (tryOrtho(tangent) || tryOrtho(fallback))
			{
				return out;
			}
			const bool useX{ std::fabs(n.x) < 0.9f };
			const V3 axis{ useX ? 1.0f : 0.0f, useX ? 0.0f : 1.0f, 0.0f };
			// n と最も揃わない軸なので、直交化した長さは 0.43 以上(退化しない)。
			const V3 o{ Sub(axis, Scale(n, Dot(axis, n))) };
			const Vector3f unit{ Vector3f{ o.x, o.y, o.z }.NormalizedUnsafe() };
			return { unit.GetX(), unit.GetY(), unit.GetZ() };
		}

		// 角の取り直しの途中の値(重み付きの和)。
		struct CornerFit final
		{
			V3 normalSum{ 0.0f, 0.0f, 0.0f };
			V3 tangentSum{ 0.0f, 0.0f, 0.0f };
			float weight{ 0.0f }; // 溶接の重み(Point = 角の角度、Fit = 面積 / 3)
			bool matched{ false };
			bool locked{ false };
		};

		WedgeResolveStats ResolveWedgeNormalsImpl(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
			const std::vector<unsigned char>& lock, const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices,
			const WedgeResolveSettings& settings, std::vector<uint32_t>* const appendedFrom)
		{
			WedgeResolveStats stats{};
			ZEN_ASSERT(indices.size() % 3 == 0);
			ZEN_ASSERT(positionRemap.size() == mesh.vertices.size());
			ZEN_ASSERT(mesh.vertexAttributes.empty() || mesh.vertexAttributes.size() == mesh.vertices.size());
			if (indices.empty() || sourceTriangles.size() < 3)
			{
				return stats;
			}
			const FacingTriangleGrid grid{ mesh, sourceTriangles };
			const auto isLocked = [&](const uint32_t v) { return v < lock.size() && (lock[v] & 1u) != 0; };

			// 元の面の点 hit の補間した法線(単位)と接線。接線は元の頂点の w が target の w と同じ符号のときだけ足す。
			const auto sampleAt = [&](const V3& p, const V3* const facing, const float targetW, V3& outNormal, V3& outTangent, bool& outTangentValid)
			{
				const FacingTriangleGrid::Hit hit{ grid.Nearest(p, facing) };
				if (hit.triangle == UINT32_MAX)
				{
					return false;
				}
				V3 n{ 0.0f, 0.0f, 0.0f };
				V3 t{ 0.0f, 0.0f, 0.0f };
				outTangentValid = false;
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t v{ sourceTriangles[static_cast<size_t>(hit.triangle) * 3 + k] };
					n = Add(n, Scale(NormalOf(mesh, v), hit.bary[k]));
					if ((mesh.vertices[v].tangent[3] < 0.0f) == (targetW < 0.0f))
					{
						t = Add(t, Scale(TangentOf(mesh, v), hit.bary[k]));
						outTangentValid = true;
					}
				}
				if (!TryNormalize(n, outNormal))
				{
					return false;
				}
				outTangent = t;
				return true;
			};

			const size_t triangleCount{ indices.size() / 3 };
			std::vector<CornerFit> corners(indices.size());
			for (size_t tIndex = 0; tIndex < triangleCount; ++tIndex)
			{
				const uint32_t* const tri{ &indices[tIndex * 3] };
				bool anyUnlocked{ false };
				for (uint32_t k = 0; k < 3; ++k)
				{
					corners[tIndex * 3 + k].locked = isLocked(tri[k]);
					anyUnlocked = anyUnlocked || !corners[tIndex * 3 + k].locked;
				}
				if (!anyUnlocked)
				{
					continue;
				}
				const V3 p[3]{ PositionOf(mesh, tri[0]), PositionOf(mesh, tri[1]), PositionOf(mesh, tri[2]) };
				const V3 cross{ Cross(Sub(p[1], p[0]), Sub(p[2], p[0])) };
				const float area{ 0.5f * Length(cross) };
				V3 faceNormal{};
				const bool hasFacing{ TryNormalize(cross, faceNormal) };
				const V3* const facing{ hasFacing ? &faceNormal : nullptr };
				if (settings.fit)
				{
					// 3 分割した 9 個の小三角形の重心(等面積)。各点は重心座標が最大の角へ(同じ値の角は等分)。
					constexpr float kThird{ 1.0f / 3.0f };
					constexpr float kSamples[9][3]{
						{ (2 + kThird) / 3, kThird / 3, kThird / 3 }, { kThird / 3, (2 + kThird) / 3, kThird / 3 }, { kThird / 3, kThird / 3, (2 + kThird) / 3 },
						{ (1 + kThird) / 3, (1 + kThird) / 3, kThird / 3 }, { (1 + kThird) / 3, kThird / 3, (1 + kThird) / 3 }, { kThird / 3, (1 + kThird) / 3, (1 + kThird) / 3 },
						{ (1 + 2 * kThird) / 3, 2 * kThird / 3, 2 * kThird / 3 }, { 2 * kThird / 3, (1 + 2 * kThird) / 3, 2 * kThird / 3 },
						{ 2 * kThird / 3, 2 * kThird / 3, (1 + 2 * kThird) / 3 } };
					const float sampleWeight{ std::max(area, 1.0e-30f) / 9.0f };
					for (const auto& b : kSamples)
					{
						const float top{ std::max(std::max(b[0], b[1]), b[2]) };
						uint32_t owners{ 0 };
						for (uint32_t k = 0; k < 3; ++k)
						{
							owners += (top - b[k] < 1.0e-6f && !corners[tIndex * 3 + k].locked) ? 1u : 0u;
						}
						if (owners == 0)
						{
							continue;
						}
						const V3 point{ Add(Add(Scale(p[0], b[0]), Scale(p[1], b[1])), Scale(p[2], b[2])) };
						for (uint32_t k = 0; k < 3; ++k)
						{
							if (top - b[k] >= 1.0e-6f || corners[tIndex * 3 + k].locked)
							{
								continue;
							}
							V3 n{}, t{};
							bool tangentValid{ false };
							if (sampleAt(point, facing, mesh.vertices[tri[k]].tangent[3], n, t, tangentValid))
							{
								CornerFit& corner{ corners[tIndex * 3 + k] };
								const float w{ sampleWeight / static_cast<float>(owners) };
								corner.normalSum = Add(corner.normalSum, Scale(n, w));
								if (tangentValid)
								{
									corner.tangentSum = Add(corner.tangentSum, Scale(t, w));
								}
								corner.matched = true;
							}
						}
					}
					for (uint32_t k = 0; k < 3; ++k)
					{
						corners[tIndex * 3 + k].weight = std::max(area, 1.0e-30f) / 3.0f;
					}
				}
				else
				{
					const float side{ 0.5f * (1.0f - kPointCornerWeight) };
					for (uint32_t k = 0; k < 3; ++k)
					{
						CornerFit& corner{ corners[tIndex * 3 + k] };
						if (corner.locked)
						{
							continue;
						}
						const V3 point{ Add(Scale(p[k], kPointCornerWeight), Scale(Add(p[(k + 1) % 3], p[(k + 2) % 3]), side)) };
						V3 n{}, t{};
						bool tangentValid{ false };
						if (sampleAt(point, facing, mesh.vertices[tri[k]].tangent[3], n, t, tangentValid))
						{
							corner.normalSum = n;
							corner.tangentSum = tangentValid ? t : V3{ 0.0f, 0.0f, 0.0f };
							corner.matched = true;
						}
						// 溶接の重み = 角の角度(退化した角は小さい正の値)。
						V3 e1{}, e2{};
						const bool ok1{ TryNormalize(Sub(p[(k + 1) % 3], p[k]), e1) };
						const bool ok2{ TryNormalize(Sub(p[(k + 2) % 3], p[k]), e2) };
						corner.weight = (ok1 && ok2) ? std::max(std::acos(std::clamp(Dot(e1, e2), -1.0f, 1.0f)), 1.0e-6f) : 1.0e-6f;
					}
				}
			}

			// 頂点ごとに角を集める(頂点 index → 角の番号の昇順。決定的)。
			std::vector<std::pair<uint32_t, uint32_t>> byVertex{};
			byVertex.reserve(indices.size());
			for (uint32_t c = 0; c < static_cast<uint32_t>(indices.size()); ++c)
			{
				if (!corners[c].locked)
				{
					byVertex.emplace_back(indices[c], c);
				}
			}
			std::sort(byVertex.begin(), byVertex.end());
			struct Cluster final
			{
				V3 normalSum{ 0.0f, 0.0f, 0.0f };
				V3 tangentSum{ 0.0f, 0.0f, 0.0f };
				V3 normal{ 0.0f, 0.0f, 1.0f };
				std::vector<uint32_t> corners{};
			};
			std::vector<Cluster> clusters{};
			for (size_t begin = 0; begin < byVertex.size();)
			{
				const uint32_t v{ byVertex[begin].first };
				size_t end{ begin };
				while (end < byVertex.size() && byVertex[end].first == v)
				{
					++end;
				}
				clusters.clear();
				bool keptOriginal{ false };
				for (size_t i = begin; i < end; ++i)
				{
					const uint32_t c{ byVertex[i].second };
					++stats.corners;
					const CornerFit& corner{ corners[c] };
					V3 n{};
					if (!corner.matched || !TryNormalize(corner.normalSum, n))
					{
						++stats.unmatchedCorners;
						keptOriginal = true; // 元の index のまま
						continue;
					}
					Cluster* target{ nullptr };
					for (Cluster& cluster : clusters)
					{
						if (Dot(cluster.normal, n) >= settings.weldCos)
						{
							target = &cluster;
							break;
						}
					}
					if (target == nullptr)
					{
						clusters.emplace_back();
						target = &clusters.back();
					}
					target->normalSum = Add(target->normalSum, Scale(n, corner.weight));
					V3 t{};
					if (TryNormalize(corner.tangentSum, t))
					{
						target->tangentSum = Add(target->tangentSum, Scale(t, corner.weight));
					}
					V3 updated{};
					if (TryNormalize(target->normalSum, updated))
					{
						target->normal = updated;
					}
					target->corners.push_back(c);
				}
				// 元の頂点の法線に最も近い塊が 1° 未満なら元の index を使う(1 つだけ)。
				const V3 original{ NormalOf(mesh, v) };
				size_t reuse{ clusters.size() };
				float bestDot{ kReuseCos };
				for (size_t k = 0; k < clusters.size(); ++k)
				{
					const float d{ Dot(clusters[k].normal, original) };
					if (d >= bestDot)
					{
						bestDot = d;
						reuse = k;
					}
				}
				uint32_t outputs{ keptOriginal ? 1u : 0u };
				for (size_t k = 0; k < clusters.size(); ++k)
				{
					if (k == reuse)
					{
						outputs += keptOriginal ? 0u : 1u;
						keptOriginal = true;
						continue; // 角は元の index のまま
					}
					StaticMeshVertex vertex{ mesh.vertices[v] };
					const V3& n{ clusters[k].normal };
					vertex.normal[0] = n.x;
					vertex.normal[1] = n.y;
					vertex.normal[2] = n.z;
					const V3 tangent{ OrthonormalTangent(n, clusters[k].tangentSum, TangentOf(mesh, v)) };
					vertex.tangent[0] = tangent.x;
					vertex.tangent[1] = tangent.y;
					vertex.tangent[2] = tangent.z;
					const uint32_t index{ static_cast<uint32_t>(mesh.vertices.size()) };
					mesh.vertices.push_back(vertex);
					if (!mesh.vertexAttributes.empty())
					{
						const StaticMeshVertexAttributes attributes{ mesh.vertexAttributes[v] };
						mesh.vertexAttributes.push_back(attributes);
					}
					positionRemap.push_back(positionRemap[v]);
					if (appendedFrom != nullptr)
					{
						appendedFrom->push_back(v);
					}
					for (const uint32_t c : clusters[k].corners)
					{
						indices[c] = index;
					}
					++stats.appendedVertices;
					++outputs;
				}
				stats.splitVertices += outputs >= 2 ? 1u : 0u;
				begin = end;
			}
			return stats;
		}

		std::vector<std::vector<uint32_t>> PartitionSourceTrianglesImpl(const RenderMeshData& mesh,
			const std::vector<uint32_t>& sourceTriangles, const std::vector<const std::vector<uint32_t>*>& targets)
		{
			std::vector<std::vector<uint32_t>> out(targets.size());
			std::vector<uint32_t> all{};
			std::vector<uint32_t> ownerOf{};
			for (uint32_t k = 0; k < static_cast<uint32_t>(targets.size()); ++k)
			{
				all.insert(all.end(), targets[k]->begin(), targets[k]->end());
				ownerOf.insert(ownerOf.end(), targets[k]->size() / 3, k);
			}
			if (targets.empty())
			{
				return out;
			}
			if (all.empty())
			{
				out.front() = sourceTriangles;
				return out;
			}
			const FacingTriangleGrid grid{ mesh, all };
			for (size_t t = 0; t + 2 < sourceTriangles.size(); t += 3)
			{
				const V3 a{ PositionOf(mesh, sourceTriangles[t]) };
				const V3 b{ PositionOf(mesh, sourceTriangles[t + 1]) };
				const V3 c{ PositionOf(mesh, sourceTriangles[t + 2]) };
				const V3 centroid{ Scale(Add(Add(a, b), c), 1.0f / 3.0f) };
				V3 n{};
				const bool hasFacing{ TryNormalize(Cross(Sub(b, a), Sub(c, a)), n) };
				FacingTriangleGrid::Hit hit{ grid.Nearest(centroid, hasFacing ? &n : nullptr) };
				if (hit.triangle == UINT32_MAX)
				{
					hit = grid.Nearest(centroid, nullptr);
				}
				const uint32_t owner{ hit.triangle == UINT32_MAX ? 0u : ownerOf[hit.triangle] };
				out[owner].insert(out[owner].end(), { sourceTriangles[t], sourceTriangles[t + 1], sourceTriangles[t + 2] });
			}
			return out;
		}

		float EstimateWeldDegreesImpl(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const std::vector<uint32_t>& positionRemap)
		{
			std::vector<std::pair<uint32_t, uint32_t>> byPosition{};
			byPosition.reserve(indices.size());
			for (const uint32_t v : indices)
			{
				byPosition.emplace_back(positionRemap[v], v);
			}
			std::sort(byPosition.begin(), byPosition.end());
			byPosition.erase(std::unique(byPosition.begin(), byPosition.end()), byPosition.end());
			std::vector<float> splitDegrees{};
			for (size_t begin = 0; begin < byPosition.size();)
			{
				size_t end{ begin };
				while (end < byPosition.size() && byPosition[end].first == byPosition[begin].first)
				{
					++end;
				}
				float minAngle{ FLT_MAX };
				for (size_t i = begin; i < end; ++i)
				{
					for (size_t j = i + 1; j < end; ++j)
					{
						V3 a{}, b{};
						if (!TryNormalize(NormalOf(mesh, byPosition[i].second), a) || !TryNormalize(NormalOf(mesh, byPosition[j].second), b))
						{
							continue;
						}
						const float d{ Dot(a, b) };
						if (d < kSplitMinCos)
						{
							minAngle = std::min(minAngle, std::acos(std::clamp(d, -1.0f, 1.0f)));
						}
					}
				}
				if (minAngle < FLT_MAX)
				{
					splitDegrees.push_back(Math::RadiansToDegrees(minAngle));
				}
				begin = end;
			}
			if (splitDegrees.size() < kWeldMinSplitPositions)
			{
				return kWeldDegreesDefault;
			}
			const size_t at{ splitDegrees.size() / 10 };
			std::nth_element(splitDegrees.begin(), splitDegrees.begin() + static_cast<std::ptrdiff_t>(at), splitDegrees.end());
			return std::clamp(splitDegrees[at] * 0.9f, kWeldDegreesMin, kWeldDegreesMax);
		}
	}

	WedgeResolveStats ResolveWedgeNormals(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices,
		const WedgeResolveSettings& settings, std::vector<uint32_t>* const appendedFrom)
	{
		return wedge_resolve::ResolveWedgeNormalsImpl(mesh, positionRemap, lock, sourceTriangles, indices, settings, appendedFrom);
	}

	std::vector<std::vector<uint32_t>> PartitionSourceTriangles(const RenderMeshData& mesh,
		const std::vector<uint32_t>& sourceTriangles, const std::vector<const std::vector<uint32_t>*>& targets)
	{
		return wedge_resolve::PartitionSourceTrianglesImpl(mesh, sourceTriangles, targets);
	}

	float EstimateWeldDegrees(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const std::vector<uint32_t>& positionRemap)
	{
		return wedge_resolve::EstimateWeldDegreesImpl(mesh, indices, positionRemap);
	}
}
