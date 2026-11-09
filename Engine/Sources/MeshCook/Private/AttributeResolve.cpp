#include "AttributeResolve.h"

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector3.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>
#include <queue>
#include <tuple>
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
			if (indices.empty() || (!settings.geometric && sourceTriangles.size() < 3))
			{
				return stats;
			}
			// Geometric(§98)は元の面を見ないので格子を作らない(空の列で作る = 問い合わせない)。
			static const std::vector<uint32_t> kNoTriangles{};
			const FacingTriangleGrid grid{ mesh, settings.geometric ? kNoTriangles : sourceTriangles };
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
				if (settings.geometric)
				{
					// §98: 角の法線 = 自分の三角形の面法線(退化した三角形の角は元のまま)。溶接の重み = 面積 / 3(面積で重み付けた頂点法線)。
					// 接線は元の接線(溶接後に新しい法線へ直交化する)。
					for (uint32_t k = 0; k < 3; ++k)
					{
						CornerFit& corner{ corners[tIndex * 3 + k] };
						if (corner.locked)
						{
							continue;
						}
						if (hasFacing)
						{
							corner.normalSum = faceNormal;
							corner.tangentSum = TangentOf(mesh, tri[k]);
							corner.matched = true;
						}
						corner.weight = std::max(area, 1.0e-30f) / 3.0f;
					}
				}
				else if (settings.fit)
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

	// §51 A 案: 簡約の後に、位置と接続を固定したまま法線の共有を選び直して解き直す(MeshletAttributeResolve::Refit)。
	//   1. 観測 = 固定方向集合(フィボナッチ球)の正射影ラスタ。元の面(sourceTriangles)の補間法線を目標に、出力の三角形の画素(三角形・重心重み)と組にする。
	//      目標が出力の面法線と逆向き(内積 < 0)の観測は捨てる(薄い部品の裏や硬いエッジの向こう側を拾った対応)。
	//   2. 角(三角形の頂点)ごとに独立の法線を解く(損失 = 1 − cos(補間して正規化した法線, 目標) の平均 + 減衰 × |n − n0|²。Adam・固定歩数)。
	//      Lock の頂点(グループ境界・サブメッシュ境界)の角は定数。
	//   3. 共有を選ぶ: 同じ元の頂点の角どうしを、損失の増分が最小の併合から全体の優先度付きキューで併合し、組の数が予算(元の頂点数 × budgetFactor)になるまで続ける。
	//      併合後は影響する候補の費用を積み直す(古い項目は版で捨てる)。
	//   4. 組を未知数にして解き直し、組ごとに出力の頂点を決める(組の法線が元の頂点の法線と 1° 未満で元の頂点が未使用なら元の index、それ以外は複製を末尾へ足す)。
	//   決定的(角の順・キューの同点は index 順・固定歩数)。MeshletCookQuality.md §51。
	namespace wedge_refit
	{
		using wedge_resolve::V3;
		using wedge_resolve::Sub;
		using wedge_resolve::Add;
		using wedge_resolve::Scale;
		using wedge_resolve::Dot;
		using wedge_resolve::Cross;
		using wedge_resolve::Length;
		using wedge_resolve::PositionOf;
		using wedge_resolve::NormalOf;
		using wedge_resolve::TangentOf;
		using wedge_resolve::TryNormalize;
		using wedge_resolve::OrthonormalTangent;

		constexpr float kReuseCos{ 0.99984769f }; // cos(1°)

		struct Observation final
		{
			uint32_t tri{ 0 };
			float w[3]{};
			float target[3]{};
		};

		[[nodiscard]] V3 NormalizedOr(const V3& a, const V3& fallback)
		{
			V3 out{};
			return TryNormalize(a, out) ? out : fallback;
		}

		// 正射影 1 方向の格子。深度(小さいほど手前)・法線(float)・三角形番号 + 重心重み。
		struct Grid final
		{
			uint32_t size{ 0 };
			std::vector<float> depth{};
			std::vector<float> normal{};   // ×3
			std::vector<uint32_t> tri{};   // UINT32_MAX = 無し
			std::vector<float> bary{};     // ×3
			std::vector<size_t> touched{}; // 書いた画素(Reset はこれだけ戻す = グループごとに格子全体を塗り直さない。DAG の cook 時間)
			void Reset(const uint32_t n, const bool withTriangles)
			{
				const size_t pixels{ static_cast<size_t>(n) * n };
				if (size == n && depth.size() == pixels && (tri.size() == pixels) == withTriangles)
				{
					for (const size_t i : touched)
					{
						depth[i] = FLT_MAX;
						normal[i * 3] = normal[i * 3 + 1] = normal[i * 3 + 2] = 0.0f;
						if (withTriangles)
						{
							tri[i] = UINT32_MAX;
							bary[i * 3] = bary[i * 3 + 1] = bary[i * 3 + 2] = 0.0f;
						}
					}
					touched.clear();
					return;
				}
				size = n;
				depth.assign(pixels, FLT_MAX);
				normal.assign(pixels * 3, 0.0f);
				tri.clear();
				bary.clear();
				if (withTriangles)
				{
					tri.assign(pixels, UINT32_MAX);
					bary.assign(pixels * 3, 0.0f);
				}
				touched.clear();
			}
		};

		struct Frame final
		{
			V3 d{}, u{}, v{};
			V3 center{};
			float radius{ 1.0f };
		};

		void FibonacciDirections(const uint32_t count, std::vector<V3>& out)
		{
			out.resize(count);
			const double golden{ static_cast<double>(Math::Pi) * (3.0 - std::sqrt(5.0)) };
			for (uint32_t i = 0; i < count; ++i)
			{
				const double z{ 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(count) };
				const double r{ std::sqrt(std::max(0.0, 1.0 - z * z)) };
				const double phi{ golden * static_cast<double>(i) + 0.37 }; // 軸・角の方向(評価に使う集合)と重ならないよう位相をずらす
				out[i] = { static_cast<float>(r * std::cos(phi)), static_cast<float>(z), static_cast<float>(r * std::sin(phi)) };
			}
		}

		[[nodiscard]] Frame FrameOf(const V3& d, const V3& center, const float radius)
		{
			Frame frame{};
			frame.d = d;
			const V3 helper{ std::fabs(d.y) < 0.9f ? V3{ 0.0f, 1.0f, 0.0f } : V3{ 1.0f, 0.0f, 0.0f } };
			frame.u = NormalizedOr(Cross(helper, d), V3{ 1.0f, 0.0f, 0.0f });
			frame.v = Cross(d, frame.u);
			frame.center = center;
			frame.radius = radius;
			return frame;
		}

		// 三角形列を深度テスト付きでラスタ(画素中心。辺の上は内側。向きは問わない)。法線は頂点法線の重心補間(正規化。退化なら面の法線)。
		// withTriangles なら三角形番号(列の中の位置 ÷ 3)と重心重みも書く。
		void Rasterize(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const Frame& frame, Grid& grid, const bool withTriangles)
		{
			const uint32_t n{ grid.size };
			const float scale{ static_cast<float>(n) / (2.0f * frame.radius) };
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				float x[3], y[3], z[3];
				V3 p[3], vn[3];
				for (uint32_t k = 0; k < 3; ++k)
				{
					p[k] = PositionOf(mesh, indices[t + k]);
					const V3 q{ Sub(p[k], frame.center) };
					x[k] = (Dot(q, frame.u) + frame.radius) * scale;
					y[k] = (Dot(q, frame.v) + frame.radius) * scale;
					z[k] = Dot(q, frame.d);
					vn[k] = NormalOf(mesh, indices[t + k]);
				}
				const float area{ (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]) };
				if (!(std::fabs(area) > 1.0e-12f))
				{
					continue;
				}
				const V3 face{ NormalizedOr(Cross(Sub(p[1], p[0]), Sub(p[2], p[0])), V3{ 0.0f, 0.0f, 1.0f }) };
				const float sign{ area > 0.0f ? 1.0f : -1.0f };
				const float invArea{ 1.0f / std::fabs(area) };
				const int32_t x0{ (std::max)(0, static_cast<int32_t>(std::floor((std::min)(x[0], (std::min)(x[1], x[2])) - 0.5f))) };
				const int32_t x1{ (std::min)(static_cast<int32_t>(n) - 1, static_cast<int32_t>(std::ceil((std::max)(x[0], (std::max)(x[1], x[2])) - 0.5f))) };
				const int32_t y0{ (std::max)(0, static_cast<int32_t>(std::floor((std::min)(y[0], (std::min)(y[1], y[2])) - 0.5f))) };
				const int32_t y1{ (std::min)(static_cast<int32_t>(n) - 1, static_cast<int32_t>(std::ceil((std::max)(y[0], (std::max)(y[1], y[2])) - 0.5f))) };
				for (int32_t py = y0; py <= y1; ++py)
				{
					const float cy{ static_cast<float>(py) + 0.5f };
					for (int32_t px = x0; px <= x1; ++px)
					{
						const float cx{ static_cast<float>(px) + 0.5f };
						const float e0{ ((x[1] - x[0]) * (cy - y[0]) - (cx - x[0]) * (y[1] - y[0])) * sign };
						const float f1{ ((x[2] - x[1]) * (cy - y[1]) - (cx - x[1]) * (y[2] - y[1])) * sign };
						const float f2{ ((x[0] - x[2]) * (cy - y[2]) - (cx - x[2]) * (y[0] - y[2])) * sign };
						if (e0 < 0.0f || f1 < 0.0f || f2 < 0.0f)
						{
							continue;
						}
						const float w0{ f1 * invArea }, w1{ f2 * invArea }, w2{ e0 * invArea };
						const float depth{ w0 * z[0] + w1 * z[1] + w2 * z[2] };
						const size_t i{ static_cast<size_t>(py) * n + static_cast<size_t>(px) };
						if (!(depth < grid.depth[i]))
						{
							continue;
						}
						if (grid.depth[i] == FLT_MAX)
						{
							grid.touched.push_back(i);
						}
						grid.depth[i] = depth;
						const V3 normal{ NormalizedOr(Add(Add(Scale(vn[0], w0), Scale(vn[1], w1)), Scale(vn[2], w2)), face) };
						grid.normal[i * 3] = normal.x;
						grid.normal[i * 3 + 1] = normal.y;
						grid.normal[i * 3 + 2] = normal.z;
						if (withTriangles)
						{
							grid.tri[i] = static_cast<uint32_t>(t / 3);
							grid.bary[i * 3] = w0;
							grid.bary[i * 3 + 1] = w1;
							grid.bary[i * 3 + 2] = w2;
						}
					}
				}
			}
		}

		// 観測を作る(元の面 → 目標の法線、出力 → 三角形と重み)。
		void BuildObservations(const RenderMeshData& mesh, const std::vector<uint32_t>& sourceTriangles, const std::vector<uint32_t>& indices,
			const MeshletRefitSettings& settings, std::vector<Observation>& out, RefitStats& stats)
		{
			V3 lo{ FLT_MAX, FLT_MAX, FLT_MAX }, hi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			const auto extend = [&](const std::vector<uint32_t>& list)
			{
				for (const uint32_t v : list)
				{
					const V3 p{ PositionOf(mesh, v) };
					lo = { (std::min)(lo.x, p.x), (std::min)(lo.y, p.y), (std::min)(lo.z, p.z) };
					hi = { (std::max)(hi.x, p.x), (std::max)(hi.y, p.y), (std::max)(hi.z, p.z) };
				}
			};
			extend(sourceTriangles);
			extend(indices);
			if (!(lo.x <= hi.x))
			{
				return;
			}
			const V3 center{ Scale(Add(lo, hi), 0.5f) };
			const float radius{ (std::max)(1.0e-6f, Length(Sub(hi, lo)) * 0.5f) };
			std::vector<V3> dirs{};
			FibonacciDirections(std::max(settings.directions, 1u), dirs);
			// 出力の面法線(逆向きの観測の判定)。
			std::vector<V3> faceNormal(indices.size() / 3);
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				const V3 a{ PositionOf(mesh, indices[t]) }, b{ PositionOf(mesh, indices[t + 1]) }, c{ PositionOf(mesh, indices[t + 2]) };
				faceNormal[t / 3] = NormalizedOr(Cross(Sub(b, a), Sub(c, a)), V3{ 0.0f, 0.0f, 0.0f });
			}
			Grid source{}, output{};
			const uint32_t size{ std::clamp(settings.resolution, 16u, 1024u) };
			for (const V3& d : dirs)
			{
				const Frame frame{ FrameOf(d, center, radius) };
				source.Reset(size, false);
				output.Reset(size, true);
				Rasterize(mesh, sourceTriangles, frame, source, false);
				Rasterize(mesh, indices, frame, output, true);
				for (size_t i = 0; i < output.tri.size(); ++i)
				{
					if (output.tri[i] == UINT32_MAX || source.depth[i] == FLT_MAX)
					{
						continue;
					}
					++stats.observations;
					const V3 target{ source.normal[i * 3], source.normal[i * 3 + 1], source.normal[i * 3 + 2] };
					if (Dot(target, faceNormal[output.tri[i]]) < 0.0f)
					{
						++stats.droppedWrongSide;
						continue;
					}
					Observation o{};
					o.tri = output.tri[i];
					std::copy(&output.bary[i * 3], &output.bary[i * 3] + 3, o.w);
					o.target[0] = target.x;
					o.target[1] = target.y;
					o.target[2] = target.z;
					out.push_back(o);
				}
			}
		}

		// 共有ラスタ(資産の元の面を固定方向で 1 回描く。RefitSourceRaster)。
		void BuildSourceRaster(const RenderMeshData& mesh, const std::vector<uint32_t>& sourceTriangles, const MeshletRefitSettings& settings, RefitSourceRaster& out)
		{
			out = RefitSourceRaster{};
			V3 lo{ FLT_MAX, FLT_MAX, FLT_MAX }, hi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (const uint32_t v : sourceTriangles)
			{
				const V3 p{ PositionOf(mesh, v) };
				lo = { (std::min)(lo.x, p.x), (std::min)(lo.y, p.y), (std::min)(lo.z, p.z) };
				hi = { (std::max)(hi.x, p.x), (std::max)(hi.y, p.y), (std::max)(hi.z, p.z) };
			}
			if (sourceTriangles.size() < 3 || !(lo.x <= hi.x))
			{
				return;
			}
			const V3 center{ Scale(Add(lo, hi), 0.5f) };
			const float radius{ (std::max)(1.0e-6f, Length(Sub(hi, lo)) * 0.5f) };
			std::vector<V3> dirs{};
			FibonacciDirections(std::max(settings.directions, 1u), dirs);
			const uint32_t size{ std::clamp(settings.resolution, 16u, 2048u) };
			out.size = size;
			out.center[0] = center.x;
			out.center[1] = center.y;
			out.center[2] = center.z;
			out.radius = radius;
			out.pixelWorld = 2.0f * radius / static_cast<float>(size);
			const size_t pixels{ static_cast<size_t>(size) * size };
			out.directions.resize(dirs.size() * 3);
			out.depth.resize(dirs.size() * pixels);
			out.normal.resize(dirs.size() * pixels * 3);
			Grid grid{};
			for (size_t k = 0; k < dirs.size(); ++k)
			{
				out.directions[k * 3] = dirs[k].x;
				out.directions[k * 3 + 1] = dirs[k].y;
				out.directions[k * 3 + 2] = dirs[k].z;
				grid.Reset(size, false);
				Rasterize(mesh, sourceTriangles, FrameOf(dirs[k], center, radius), grid, false);
				std::copy(grid.depth.begin(), grid.depth.end(), out.depth.begin() + static_cast<ptrdiff_t>(k * pixels));
				for (size_t i = 0; i < pixels * 3; ++i)
				{
					out.normal[k * pixels * 3 + i] = static_cast<int8_t>(std::lround(std::clamp(grid.normal[i], -1.0f, 1.0f) * 127.0f));
				}
			}
		}

		// 共有ラスタに対する観測: 出力の三角形を同じ枠で走査し、画素の深度が元の面の深度と許容差の中なら(= 元の面でその画素に見える面)その画素の
		// 元の法線を目標にする(出力側の深度バッファは持たない = 出力どうしの重なりは、許容差の中なら両方とも観測になる)。逆向きは捨てる。
		void BuildObservationsShared(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const RefitSourceRaster& shared,
			const float depthTolerance, std::vector<Observation>& out, RefitStats& stats)
		{
			const uint32_t n{ shared.size };
			if (n == 0 || indices.size() < 3)
			{
				return;
			}
			const size_t pixels{ static_cast<size_t>(n) * n };
			const V3 center{ shared.center[0], shared.center[1], shared.center[2] };
			const float scale{ static_cast<float>(n) / (2.0f * shared.radius) };
			const size_t directions{ shared.directions.size() / 3 };
			for (size_t k = 0; k < directions; ++k)
			{
				const V3 d{ shared.directions[k * 3], shared.directions[k * 3 + 1], shared.directions[k * 3 + 2] };
				const Frame frame{ FrameOf(d, center, shared.radius) };
				const float* const sourceDepth{ shared.depth.data() + k * pixels };
				const int8_t* const sourceNormal{ shared.normal.data() + k * pixels * 3 };
				for (size_t t = 0; t + 2 < indices.size(); t += 3)
				{
					float x[3], y[3], z[3];
					V3 p[3];
					for (uint32_t j = 0; j < 3; ++j)
					{
						p[j] = PositionOf(mesh, indices[t + j]);
						const V3 q{ Sub(p[j], frame.center) };
						x[j] = (Dot(q, frame.u) + frame.radius) * scale;
						y[j] = (Dot(q, frame.v) + frame.radius) * scale;
						z[j] = Dot(q, frame.d);
					}
					const float area{ (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]) };
					if (!(std::fabs(area) > 1.0e-12f))
					{
						continue;
					}
					const V3 face{ NormalizedOr(Cross(Sub(p[1], p[0]), Sub(p[2], p[0])), V3{ 0.0f, 0.0f, 0.0f }) };
					const float sign{ area > 0.0f ? 1.0f : -1.0f };
					const float invArea{ 1.0f / std::fabs(area) };
					const int32_t x0{ (std::max)(0, static_cast<int32_t>(std::floor((std::min)(x[0], (std::min)(x[1], x[2])) - 0.5f))) };
					const int32_t x1{ (std::min)(static_cast<int32_t>(n) - 1, static_cast<int32_t>(std::ceil((std::max)(x[0], (std::max)(x[1], x[2])) - 0.5f))) };
					const int32_t y0{ (std::max)(0, static_cast<int32_t>(std::floor((std::min)(y[0], (std::min)(y[1], y[2])) - 0.5f))) };
					const int32_t y1{ (std::min)(static_cast<int32_t>(n) - 1, static_cast<int32_t>(std::ceil((std::max)(y[0], (std::max)(y[1], y[2])) - 0.5f))) };
					for (int32_t py = y0; py <= y1; ++py)
					{
						const float cy{ static_cast<float>(py) + 0.5f };
						for (int32_t px = x0; px <= x1; ++px)
						{
							const float cx{ static_cast<float>(px) + 0.5f };
							const float e0{ ((x[1] - x[0]) * (cy - y[0]) - (cx - x[0]) * (y[1] - y[0])) * sign };
							const float f1{ ((x[2] - x[1]) * (cy - y[1]) - (cx - x[1]) * (y[2] - y[1])) * sign };
							const float f2{ ((x[0] - x[2]) * (cy - y[2]) - (cx - x[2]) * (y[0] - y[2])) * sign };
							if (e0 < 0.0f || f1 < 0.0f || f2 < 0.0f)
							{
								continue;
							}
							const size_t i{ static_cast<size_t>(py) * n + static_cast<size_t>(px) };
							if (sourceDepth[i] == FLT_MAX)
							{
								continue;
							}
							const float w0{ f1 * invArea }, w1{ f2 * invArea }, w2{ e0 * invArea };
							const float depth{ w0 * z[0] + w1 * z[1] + w2 * z[2] };
							if (!(std::fabs(depth - sourceDepth[i]) <= depthTolerance))
							{
								continue;
							}
							++stats.observations;
							const V3 target{ NormalizedOr(V3{ static_cast<float>(sourceNormal[i * 3]), static_cast<float>(sourceNormal[i * 3 + 1]), static_cast<float>(sourceNormal[i * 3 + 2]) }, V3{ 0.0f, 0.0f, 0.0f }) };
							if (Dot(target, face) < 0.0f)
							{
								++stats.droppedWrongSide;
								continue;
							}
							Observation o{};
							o.tri = static_cast<uint32_t>(t / 3);
							o.w[0] = w0;
							o.w[1] = w1;
							o.w[2] = w2;
							o.target[0] = target.x;
							o.target[1] = target.y;
							o.target[2] = target.z;
							out.push_back(o);
						}
					}
				}
			}
		}

		// 線形最小二乗: 損失 = mean|Σ w·n − t|²(正規化なし)+ damping' × mean|n − n0|² を正規方程式で解く(三角形ごとの 3×3 ブロックに集計 → 変数ごとの疎行列 →
		// 共役勾配 固定回数)。解いた後に正規化。Adam と同じ入出力。
		void FitNormalsLinear(const std::vector<Observation>& obs, const std::vector<uint32_t>& unknownOfCorner, const std::vector<V3>& cornerConstant,
			std::vector<V3>& variables, const std::vector<V3>& initial, const MeshletRefitSettings& settings)
		{
			const size_t nv{ variables.size() };
			if (nv == 0 || obs.empty())
			{
				return;
			}
			const size_t triangles{ unknownOfCorner.size() / 3 };
			std::vector<double> block(triangles * 9, 0.0); // 三角形ごとの Σ w_k w_l
			std::vector<V3> rhsCorner(unknownOfCorner.size(), V3{}); // 角ごとの Σ w_k (t − Σ_const w_l c_l)
			const float invK{ 1.0f / static_cast<float>(obs.size()) };
			for (const Observation& o : obs)
			{
				V3 t{ o.target[0], o.target[1], o.target[2] };
				for (uint32_t l = 0; l < 3; ++l)
				{
					const uint32_t c{ o.tri * 3 + l };
					if (unknownOfCorner[c] == UINT32_MAX)
					{
						t = Sub(t, Scale(cornerConstant[c], o.w[l]));
					}
				}
				double* const b{ block.data() + static_cast<size_t>(o.tri) * 9 };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t c{ o.tri * 3 + k };
					if (unknownOfCorner[c] == UINT32_MAX)
					{
						continue;
					}
					rhsCorner[c] = Add(rhsCorner[c], Scale(t, o.w[k] * invK));
					for (uint32_t l = 0; l < 3; ++l)
					{
						b[k * 3 + l] += static_cast<double>(o.w[k]) * static_cast<double>(o.w[l]) * static_cast<double>(invK);
					}
				}
			}
			// 変数ごとの疎行列(行 = 変数。列は三角形の他の角の変数。同じ変数が同じ三角形に 2 回現れる(併合後)分も足す)。
			std::vector<std::vector<std::pair<uint32_t, double>>> rows(nv);
			std::vector<V3> rhs(nv, V3{});
			std::vector<double> diagonal(nv, 0.0);
			for (size_t t = 0; t < triangles; ++t)
			{
				const double* const b{ block.data() + t * 9 };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t ik{ unknownOfCorner[t * 3 + k] };
					if (ik == UINT32_MAX)
					{
						continue;
					}
					rhs[ik] = Add(rhs[ik], rhsCorner[t * 3 + k]);
					for (uint32_t l = 0; l < 3; ++l)
					{
						const uint32_t il{ unknownOfCorner[t * 3 + l] };
						if (il == UINT32_MAX)
						{
							continue;
						}
						if (il == ik)
						{
							diagonal[ik] += b[k * 3 + l];
						}
						else
						{
							rows[ik].emplace_back(il, b[k * 3 + l]);
						}
					}
				}
			}
			const double damp{ 2.0 * static_cast<double>(settings.damping) / static_cast<double>(nv) };
			for (size_t i = 0; i < nv; ++i)
			{
				std::sort(rows[i].begin(), rows[i].end(), [](const auto& a, const auto& b) { return a.first < b.first; }); // 決定的な加算順
				diagonal[i] += damp;
				rhs[i] = Add(rhs[i], Scale(initial[i], static_cast<float>(damp)));
			}
			const auto multiply = [&](const std::vector<V3>& x, std::vector<V3>& y)
			{
				for (size_t i = 0; i < nv; ++i)
				{
					V3 s{ Scale(x[i], static_cast<float>(diagonal[i])) };
					for (const auto& [j, a] : rows[i])
					{
						s = Add(s, Scale(x[j], static_cast<float>(a)));
					}
					y[i] = s;
				}
			};
			// 共役勾配(3 軸を同時に。初期値 = initial)。
			std::vector<V3> x{ initial }, r(nv), p(nv), q(nv);
			multiply(x, q);
			double rr{ 0.0 };
			for (size_t i = 0; i < nv; ++i)
			{
				r[i] = Sub(rhs[i], q[i]);
				p[i] = r[i];
				rr += static_cast<double>(Dot(r[i], r[i]));
			}
			for (uint32_t it = 0; it < settings.linearIterations && rr > 1.0e-20; ++it)
			{
				multiply(p, q);
				double pq{ 0.0 };
				for (size_t i = 0; i < nv; ++i)
				{
					pq += static_cast<double>(Dot(p[i], q[i]));
				}
				if (!(pq > 0.0))
				{
					break;
				}
				const float alpha{ static_cast<float>(rr / pq) };
				double rrNext{ 0.0 };
				for (size_t i = 0; i < nv; ++i)
				{
					x[i] = Add(x[i], Scale(p[i], alpha));
					r[i] = Sub(r[i], Scale(q[i], alpha));
					rrNext += static_cast<double>(Dot(r[i], r[i]));
				}
				const float beta{ static_cast<float>(rrNext / rr) };
				rr = rrNext;
				for (size_t i = 0; i < nv; ++i)
				{
					p[i] = Add(r[i], Scale(p[i], beta));
				}
			}
			for (size_t i = 0; i < nv; ++i)
			{
				variables[i] = NormalizedOr(x[i], initial[i]);
			}
		}

		// 損失 = mean(1 − cos(補間して正規化した法線, 目標)) + damping × mean|n − n0|²。unknown[c] = 角 c の未知数番号(UINT32_MAX = 定数)。
		// variables = 未知数の法線(入出力)、constants = 定数の角の法線(角ごと)。Adam・固定歩数。
		void FitNormals(const std::vector<Observation>& obs, const std::vector<uint32_t>& unknownOfCorner, const std::vector<V3>& cornerConstant,
			std::vector<V3>& variables, const std::vector<V3>& initial, const MeshletRefitSettings& settings)
		{
			const size_t nv{ variables.size() };
			if (nv == 0 || obs.empty())
			{
				return;
			}
			std::vector<V3> m(nv, V3{}), v(nv, V3{}), g(nv, V3{});
			const float invK{ 1.0f / static_cast<float>(obs.size()) };
			const float lr{ settings.learningRate };
			const float b1{ 0.9f }, b2{ 0.999f };
			float b1t{ 1.0f }, b2t{ 1.0f };
			for (uint32_t it = 1; it <= settings.iterations; ++it)
			{
				for (V3& x : g)
				{
					x = V3{};
				}
				for (const Observation& o : obs)
				{
					V3 n{};
					V3 corner[3];
					uint32_t id[3];
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t c{ o.tri * 3 + k };
						id[k] = unknownOfCorner[c];
						corner[k] = id[k] == UINT32_MAX ? cornerConstant[c] : variables[id[k]];
						n = Add(n, Scale(corner[k], o.w[k]));
					}
					const float len{ Length(n) };
					if (!(len > 1.0e-12f))
					{
						continue;
					}
					const V3 nh{ Scale(n, 1.0f / len) };
					const V3 target{ o.target[0], o.target[1], o.target[2] };
					const float cosine{ Dot(nh, target) };
					// d(1 − cos)/dn = −(target − cos·nh) / |n|
					const V3 gn{ Scale(Sub(target, Scale(nh, cosine)), -invK / len) };
					for (uint32_t k = 0; k < 3; ++k)
					{
						if (id[k] != UINT32_MAX)
						{
							g[id[k]] = Add(g[id[k]], Scale(gn, o.w[k]));
						}
					}
				}
				b1t *= b1;
				b2t *= b2;
				const float damp{ 2.0f * settings.damping / static_cast<float>(nv) };
				for (size_t i = 0; i < nv; ++i)
				{
					const V3 grad{ Add(g[i], Scale(Sub(variables[i], initial[i]), damp)) };
					m[i] = Add(Scale(m[i], b1), Scale(grad, 1.0f - b1));
					v[i] = { b2 * v[i].x + (1.0f - b2) * grad.x * grad.x, b2 * v[i].y + (1.0f - b2) * grad.y * grad.y, b2 * v[i].z + (1.0f - b2) * grad.z * grad.z };
					const V3 mh{ Scale(m[i], 1.0f / (1.0f - b1t)) };
					const V3 vh{ Scale(v[i], 1.0f / (1.0f - b2t)) };
					variables[i].x -= lr * mh.x / (std::sqrt(vh.x) + 1.0e-12f);
					variables[i].y -= lr * mh.y / (std::sqrt(vh.y) + 1.0e-12f);
					variables[i].z -= lr * mh.z / (std::sqrt(vh.z) + 1.0e-12f);
				}
			}
			for (size_t i = 0; i < nv; ++i)
			{
				variables[i] = NormalizedOr(variables[i], initial[i]);
			}
		}

		struct MergeCandidate final
		{
			double cost{ 0.0 };
			uint32_t a{ 0 }, b{ 0 };
			uint32_t versionA{ 0 }, versionB{ 0 };
			bool operator>(const MergeCandidate& o) const
			{
				return std::tie(cost, a, b) > std::tie(o.cost, o.a, o.b);
			}
		};

		RefitStats RefitWedgeNormalsImpl(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
			const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices, const MeshletRefitSettings& settings,
			std::vector<uint32_t>* const appendedFrom, const RefitSourceRaster* const shared, const float depthTolerance)
		{
			RefitStats stats{};
			const size_t cornerCount{ indices.size() };
			if (cornerCount < 3 || (shared == nullptr && sourceTriangles.size() < 3))
			{
				return stats;
			}
			const auto isLocked = [&](const uint32_t v) { return v < lock.size() && lock[v] != 0; };
			// 1. 観測(共有ラスタがあれば出力だけを描く)。
			std::vector<Observation> obs{};
			if (shared != nullptr)
			{
				BuildObservationsShared(mesh, indices, *shared, (std::max)(depthTolerance, settings.depthTolerancePixels * shared->pixelWorld), obs, stats);
			}
			else
			{
				BuildObservations(mesh, sourceTriangles, indices, settings, obs, stats);
			}
			stats.observationBytes = obs.size() * sizeof(Observation);
			if (obs.empty())
			{
				return stats;
			}
			// 2. 角ごとに独立の法線(Lock の頂点の角は定数)。
			std::vector<V3> cornerNormal(cornerCount);
			std::vector<uint32_t> unknownOfCorner(cornerCount, UINT32_MAX);
			std::vector<V3> variables{}, initial{};
			for (size_t c = 0; c < cornerCount; ++c)
			{
				cornerNormal[c] = NormalizedOr(NormalOf(mesh, indices[c]), V3{ 0.0f, 0.0f, 1.0f });
				if (!isLocked(indices[c]))
				{
					unknownOfCorner[c] = static_cast<uint32_t>(variables.size());
					variables.push_back(cornerNormal[c]);
					initial.push_back(cornerNormal[c]);
				}
			}
			stats.corners = static_cast<uint32_t>(variables.size());
			(settings.linearSolve ? FitNormalsLinear : FitNormals)(obs, unknownOfCorner, cornerNormal, variables, initial, settings);
			for (size_t c = 0; c < cornerCount; ++c)
			{
				if (unknownOfCorner[c] != UINT32_MAX)
				{
					cornerNormal[c] = variables[unknownOfCorner[c]];
				}
			}
			// 3. 共有を選ぶ(同じ元の頂点の角どうし。Lock の角は併合しない)。観測の重み = 角が受ける重みの和。
			std::vector<float> cornerWeight(cornerCount, 0.0f);
			for (const Observation& o : obs)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					cornerWeight[o.tri * 3 + k] += o.w[k];
				}
			}
			// 元の頂点ごとの角の列(角の順)。
			std::vector<std::pair<uint32_t, uint32_t>> byVertex{};
			byVertex.reserve(cornerCount);
			for (uint32_t c = 0; c < cornerCount; ++c)
			{
				byVertex.emplace_back(indices[c], c);
			}
			std::stable_sort(byVertex.begin(), byVertex.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
			std::vector<uint32_t> groupOfCorner(cornerCount);
			std::iota(groupOfCorner.begin(), groupOfCorner.end(), 0u);
			std::vector<V3> groupSum(cornerCount);
			std::vector<std::vector<uint32_t>> members(cornerCount);
			std::vector<uint32_t> version(cornerCount, 0);
			std::vector<unsigned char> alive(cornerCount, 1);
			for (uint32_t c = 0; c < cornerCount; ++c)
			{
				groupSum[c] = Scale(cornerNormal[c], cornerWeight[c]);
				members[c] = { c };
			}
			const auto groupNormal = [&](const uint32_t g) { return NormalizedOr(groupSum[g], cornerNormal[members[g].front()]); };
			const auto groupCost = [&](const uint32_t g, const V3& n)
			{
				double cost{ 0.0 };
				for (const uint32_t c : members[g])
				{
					cost += static_cast<double>(cornerWeight[c]) * (1.0 - static_cast<double>(Dot(cornerNormal[c], n)));
				}
				return cost;
			};
			const auto mergeCost = [&](const uint32_t a, const uint32_t b)
			{
				const V3 merged{ NormalizedOr(Add(groupSum[a], groupSum[b]), groupNormal(a)) };
				return groupCost(a, merged) + groupCost(b, merged) - groupCost(a, groupNormal(a)) - groupCost(b, groupNormal(b));
			};
			// 元の頂点ごとの候補(Lock の角は 1 角 1 組のまま)。
			size_t groups{ cornerCount };
			std::priority_queue<MergeCandidate, std::vector<MergeCandidate>, std::greater<MergeCandidate>> heap{};
			std::vector<std::vector<uint32_t>> peers(cornerCount); // 角 → 同じ元の頂点の角(併合候補の相手。自分も含む)
			size_t uniqueVertices{ 0 };
			for (size_t begin = 0; begin < byVertex.size();)
			{
				size_t end{ begin };
				while (end < byVertex.size() && byVertex[end].first == byVertex[begin].first)
				{
					++end;
				}
				++uniqueVertices;
				if (isLocked(byVertex[begin].first))
				{
					// Lock の頂点: 角を最初から 1 組にする(費用なし。併合の候補にはしない)。
					const uint32_t first{ byVertex[begin].second };
					for (size_t i = begin + 1; i < end; ++i)
					{
						const uint32_t c{ byVertex[i].second };
						groupOfCorner[c] = first;
						members[first].push_back(c);
						members[c].clear();
						alive[c] = 0;
						--groups;
					}
				}
				else
				{
					std::vector<uint32_t> list{};
					for (size_t i = begin; i < end; ++i)
					{
						list.push_back(byVertex[i].second);
					}
					for (const uint32_t c : list)
					{
						peers[c] = list;
					}
					for (size_t i = 0; i < list.size(); ++i)
					{
						for (size_t j = i + 1; j < list.size(); ++j)
						{
							heap.push(MergeCandidate{ mergeCost(list[i], list[j]), list[i], list[j], 0, 0 });
						}
					}
				}
				begin = end;
			}
			const size_t budget{ (std::max<size_t>)(uniqueVertices, static_cast<size_t>(std::llround(static_cast<double>(uniqueVertices) * (std::max)(settings.budgetFactor, 0.0f)))) };
			stats.budget = static_cast<uint32_t>(budget);
			stats.inputVertices = static_cast<uint32_t>(uniqueVertices);
			while (groups > budget && !heap.empty())
			{
				const MergeCandidate top{ heap.top() };
				heap.pop();
				if (!alive[top.a] || !alive[top.b] || version[top.a] != top.versionA || version[top.b] != top.versionB)
				{
					continue;
				}
				groupSum[top.a] = Add(groupSum[top.a], groupSum[top.b]);
				members[top.a].insert(members[top.a].end(), members[top.b].begin(), members[top.b].end());
				for (const uint32_t c : members[top.b])
				{
					groupOfCorner[c] = top.a;
				}
				members[top.b].clear();
				alive[top.b] = 0;
				++version[top.a];
				--groups;
				++stats.merges;
				for (const uint32_t other : peers[top.a])
				{
					const uint32_t g{ groupOfCorner[other] };
					if (g != top.a && alive[g] && other == members[g].front())
					{
						heap.push(MergeCandidate{ mergeCost(top.a, g), (std::min)(top.a, g), (std::max)(top.a, g), version[(std::min)(top.a, g)], version[(std::max)(top.a, g)] });
					}
				}
			}
			stats.groups = static_cast<uint32_t>(groups);
			// 4. 組を未知数にして解き直す。
			std::vector<uint32_t> unknownOfGroup(cornerCount, UINT32_MAX);
			variables.clear();
			initial.clear();
			for (uint32_t c = 0; c < cornerCount; ++c)
			{
				const uint32_t g{ groupOfCorner[c] };
				if (!alive[g] || isLocked(indices[c]))
				{
					continue;
				}
				if (unknownOfGroup[g] == UINT32_MAX)
				{
					unknownOfGroup[g] = static_cast<uint32_t>(variables.size());
					variables.push_back(groupNormal(g));
					initial.push_back(groupNormal(g));
				}
				unknownOfCorner[c] = unknownOfGroup[g];
			}
			(settings.linearSolve ? FitNormalsLinear : FitNormals)(obs, unknownOfCorner, cornerNormal, variables, initial, settings);
			// 解き直した組の法線が元の頂点の法線より当てはめの損失を増やすなら元に戻す(組ごと。観測の損失を角の重みで組へ配り、
			// 解いた値と元の値で比べる。組の間の相互作用は無視する近似)。= 当てはめの視点では元より悪くならない。
			{
				std::vector<V3> originalOfGroup(variables.size());
				for (uint32_t c = 0; c < cornerCount; ++c)
				{
					if (unknownOfCorner[c] != UINT32_MAX)
					{
						originalOfGroup[unknownOfCorner[c]] = NormalizedOr(NormalOf(mesh, indices[c]), variables[unknownOfCorner[c]]);
					}
				}
				std::vector<double> lossFit(variables.size(), 0.0), lossOriginal(variables.size(), 0.0);
				const auto accumulate = [&](const std::vector<V3>& values, std::vector<double>& loss)
				{
					for (const Observation& o : obs)
					{
						V3 n{};
						uint32_t id[3];
						for (uint32_t k = 0; k < 3; ++k)
						{
							const uint32_t c{ o.tri * 3 + k };
							id[k] = unknownOfCorner[c];
							n = Add(n, Scale(id[k] == UINT32_MAX ? cornerNormal[c] : values[id[k]], o.w[k]));
						}
						const V3 nh{ NormalizedOr(n, V3{ 0.0f, 0.0f, 1.0f }) };
						const double l{ 1.0 - static_cast<double>(Dot(nh, V3{ o.target[0], o.target[1], o.target[2] })) };
						for (uint32_t k = 0; k < 3; ++k)
						{
							if (id[k] != UINT32_MAX)
							{
								loss[id[k]] += l * static_cast<double>(o.w[k]);
							}
						}
					}
				};
				accumulate(variables, lossFit);
				accumulate(originalOfGroup, lossOriginal);
				for (size_t i = 0; i < variables.size(); ++i)
				{
					if (lossFit[i] > lossOriginal[i])
					{
						variables[i] = originalOfGroup[i];
						++stats.revertedGroups;
					}
				}
			}
			// 出力: 組ごとに頂点(元の頂点の法線と 1° 未満で未使用なら元の index、それ以外は複製)。角の順で決める。
			// 複製の前に、既にある頂点(前の段が足した複製など。同じ位置の代表・UV・色・接線の w で法線が 1° 未満)を探す。見つかった数は常に数え、
			// 使うのは settings.reuseExisting のときだけ(DAG で段ごとに同じ複製が積み上がる分の計測と抑止。§51)。既にある頂点は複数の組が共有してよい
			// (互いに 1° 未満 = 取り込みの丸めと同じ幅)。
			const float reuseCos{ std::cos(Math::DegreesToRadians((std::max)(settings.reuseDegrees, 0.0f))) }; // 既定 1° = kReuseCos
			std::vector<std::vector<uint32_t>> verticesOfPosition(mesh.vertices.size());
			for (uint32_t v = 0; v < static_cast<uint32_t>(mesh.vertices.size()); ++v)
			{
				const uint32_t p{ v < positionRemap.size() ? positionRemap[v] : v };
				if (p < verticesOfPosition.size())
				{
					verticesOfPosition[p].push_back(v);
				}
			}
			const auto findExisting = [&](const uint32_t v, const V3& n) -> uint32_t
			{
				const uint32_t p{ v < positionRemap.size() ? positionRemap[v] : v };
				if (p >= verticesOfPosition.size())
				{
					return UINT32_MAX;
				}
				const StaticMeshVertex& source{ mesh.vertices[v] };
				for (const uint32_t other : verticesOfPosition[p])
				{
					if (other == v)
					{
						continue;
					}
					const StaticMeshVertex& x{ mesh.vertices[other] };
					if (x.uv[0] != source.uv[0] || x.uv[1] != source.uv[1] || x.tangent[3] != source.tangent[3])
					{
						continue;
					}
					if (!mesh.vertexAttributes.empty() && std::memcmp(&mesh.vertexAttributes[other], &mesh.vertexAttributes[v], sizeof(StaticMeshVertexAttributes)) != 0)
					{
						continue;
					}
					if (Dot(n, NormalizedOr(NormalOf(mesh, other), V3{ 0.0f, 0.0f, 0.0f })) >= reuseCos)
					{
						return other;
					}
				}
				return UINT32_MAX;
			};
			std::vector<unsigned char> originalClaimed(mesh.vertices.size(), 0);
			std::vector<uint32_t> outputOfGroup(cornerCount, UINT32_MAX);
			for (uint32_t c = 0; c < cornerCount; ++c)
			{
				const uint32_t v{ indices[c] };
				if (isLocked(v))
				{
					continue;
				}
				const uint32_t g{ groupOfCorner[c] };
				if (outputOfGroup[g] == UINT32_MAX)
				{
					const V3 n{ variables[unknownOfGroup[g]] };
					const V3 original{ NormalizedOr(NormalOf(mesh, v), n) };
					const uint32_t existing{ Dot(n, original) >= reuseCos && !originalClaimed[v] ? UINT32_MAX : findExisting(v, n) };
					if (existing != UINT32_MAX)
					{
						++stats.matchedExisting;
					}
					if (Dot(n, original) >= reuseCos && !originalClaimed[v])
					{
						originalClaimed[v] = 1;
						outputOfGroup[g] = v;
						++stats.reusedOriginal;
					}
					else if (existing != UINT32_MAX && settings.reuseExisting)
					{
						outputOfGroup[g] = existing;
						++stats.reusedExisting;
					}
					else
					{
						StaticMeshVertex vertex{ mesh.vertices[v] };
						vertex.normal[0] = n.x;
						vertex.normal[1] = n.y;
						vertex.normal[2] = n.z;
						const V3 tangent{ OrthonormalTangent(n, TangentOf(mesh, v), TangentOf(mesh, v)) };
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
						if (positionRemap[v] < verticesOfPosition.size())
						{
							verticesOfPosition[positionRemap[v]].push_back(index); // 後の組の候補にする(同じ呼び出しの中でも 1° 未満なら共有)
						}
						if (appendedFrom != nullptr)
						{
							appendedFrom->push_back(v);
						}
						outputOfGroup[g] = index;
						++stats.appendedVertices;
					}
				}
				indices[c] = outputOfGroup[g];
			}
			return stats;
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

	RefitStats RefitWedgeNormals(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
		const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices, const MeshletRefitSettings& settings, std::vector<uint32_t>* const appendedFrom,
		const RefitSourceRaster* const shared, const float depthTolerance)
	{
		return wedge_refit::RefitWedgeNormalsImpl(mesh, positionRemap, lock, sourceTriangles, indices, settings, appendedFrom, shared, depthTolerance);
	}

	void BuildRefitSourceRaster(const RenderMeshData& mesh, const std::vector<uint32_t>& sourceTriangles, const MeshletRefitSettings& settings, RefitSourceRaster& out)
	{
		wedge_refit::BuildSourceRaster(mesh, sourceTriangles, settings, out);
	}

	// §102: 位置の当てはめ。出力の三角形の 9 点の標本から元の面の最近点への二乗距離の和を、固定されていない位置(位置の代表)について Jacobi で減らす。
	namespace wedge_resolve
	{
		PositionFitStats FitVertexPositionsImpl(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
			const std::vector<unsigned char>& openBorder, const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices,
			const PositionFitSettings& settings, std::vector<uint32_t>* const appendedFrom)
		{
			constexpr uint32_t kNoVertex{ UINT32_MAX };
			PositionFitStats stats{};
			ZEN_ASSERT(indices.size() % 3 == 0);
			ZEN_ASSERT(positionRemap.size() == mesh.vertices.size());
			if (indices.size() < 3 || sourceTriangles.size() < 3 || !(settings.maxMove > 0.0f))
			{
				return stats;
			}
			const FacingTriangleGrid grid{ mesh, sourceTriangles };
			const auto isLocked = [&](const uint32_t v) { return v < lock.size() && (lock[v] & 1u) != 0; };
			const auto isOpen = [&](const uint32_t canonical) { return canonical < openBorder.size() && openBorder[canonical] != 0; };

			// 位置の代表 → 局所番号。動かせるのは、その代表のどの頂点も Lock でなく、開いた縁でない位置。
			std::vector<uint32_t> canonicalOf(indices.size());
			std::vector<uint32_t> canonicals{};
			std::vector<uint32_t> localOf{};
			{
				std::vector<std::pair<uint32_t, uint32_t>> order{}; // (代表, 頂点)
				order.reserve(indices.size());
				for (const uint32_t v : indices)
				{
					order.emplace_back(positionRemap[v], v);
				}
				std::sort(order.begin(), order.end());
				order.erase(std::unique(order.begin(), order.end()), order.end());
				for (const auto& [c, v] : order)
				{
					if (canonicals.empty() || canonicals.back() != c)
					{
						canonicals.push_back(c);
					}
				}
			}
			const uint32_t positionCount{ static_cast<uint32_t>(canonicals.size()) };
			const auto localIndexOf = [&](const uint32_t canonical)
			{
				return static_cast<uint32_t>(std::lower_bound(canonicals.begin(), canonicals.end(), canonical) - canonicals.begin());
			};
			std::vector<uint8_t> movable(positionCount, 1);
			std::vector<V3> original(positionCount);
			std::vector<V3> current(positionCount);
			for (uint32_t c = 0; c < positionCount; ++c)
			{
				movable[c] = isOpen(canonicals[c]) ? uint8_t{ 0 } : uint8_t{ 1 };
			}
			for (size_t i = 0; i < indices.size(); ++i)
			{
				const uint32_t v{ indices[i] };
				const uint32_t c{ localIndexOf(positionRemap[v]) };
				canonicalOf[i] = c;
				original[c] = PositionOf(mesh, v);
				current[c] = original[c];
				if (isLocked(v))
				{
					movable[c] = 0;
				}
			}
			for (uint32_t c = 0; c < positionCount; ++c)
			{
				stats.positions += movable[c] != 0 ? 1u : 0u;
			}
			if (stats.positions == 0)
			{
				return stats;
			}

			constexpr float kThird{ 1.0f / 3.0f };
			constexpr float kSamples[9][3]{
				{ (2 + kThird) / 3, kThird / 3, kThird / 3 }, { kThird / 3, (2 + kThird) / 3, kThird / 3 }, { kThird / 3, kThird / 3, (2 + kThird) / 3 },
				{ (1 + kThird) / 3, (1 + kThird) / 3, kThird / 3 }, { (1 + kThird) / 3, kThird / 3, (1 + kThird) / 3 }, { kThird / 3, (1 + kThird) / 3, (1 + kThird) / 3 },
				{ (1 + 2 * kThird) / 3, 2 * kThird / 3, 2 * kThird / 3 }, { 2 * kThird / 3, (1 + 2 * kThird) / 3, 2 * kThird / 3 },
				{ 2 * kThird / 3, 2 * kThird / 3, (1 + 2 * kThird) / 3 } };
			const size_t triangleCount{ indices.size() / 3 };
			std::vector<V3> faceNormal(triangleCount);
			std::vector<V3> numerator(positionCount);
			std::vector<float> denominator(positionCount);
			// 1 回の走査: 標本の誤差を集め(move = true なら勾配も)、二乗平均を返す。
			const auto accumulate = [&](const bool move) -> double
			{
				double error{ 0.0 };
				double weightSum{ 0.0 };
				if (move)
				{
					std::fill(numerator.begin(), numerator.end(), V3{ 0.0f, 0.0f, 0.0f });
					std::fill(denominator.begin(), denominator.end(), 0.0f);
				}
				for (size_t t = 0; t < triangleCount; ++t)
				{
					const uint32_t c[3]{ canonicalOf[t * 3], canonicalOf[t * 3 + 1], canonicalOf[t * 3 + 2] };
					const V3 p[3]{ current[c[0]], current[c[1]], current[c[2]] };
					const V3 cross{ Cross(Sub(p[1], p[0]), Sub(p[2], p[0])) };
					const float area{ 0.5f * Length(cross) };
					V3 n{};
					const bool hasFacing{ TryNormalize(cross, n) };
					faceNormal[t] = hasFacing ? n : V3{ 0.0f, 0.0f, 0.0f };
					if (!(area > 1.0e-30f))
					{
						continue;
					}
					const float w{ area / 9.0f };
					for (const auto& b : kSamples)
					{
						const V3 s{ Add(Add(Scale(p[0], b[0]), Scale(p[1], b[1])), Scale(p[2], b[2])) };
						const FacingTriangleGrid::Hit hit{ grid.Nearest(s, hasFacing ? &n : nullptr) };
						if (hit.triangle == UINT32_MAX)
						{
							continue;
						}
						V3 q{ 0.0f, 0.0f, 0.0f };
						for (uint32_t k = 0; k < 3; ++k)
						{
							q = Add(q, Scale(PositionOf(mesh, sourceTriangles[static_cast<size_t>(hit.triangle) * 3 + k]), hit.bary[k]));
						}
						const V3 d{ Sub(s, q) };
						error += static_cast<double>(w) * static_cast<double>(Dot(d, d));
						weightSum += static_cast<double>(w);
						if (move)
						{
							for (uint32_t k = 0; k < 3; ++k)
							{
								if (movable[c[k]] != 0)
								{
									numerator[c[k]] = Add(numerator[c[k]], Scale(d, w * b[k]));
									denominator[c[k]] += w * b[k] * b[k];
								}
							}
						}
					}
				}
				return weightSum > 0.0 ? error / weightSum : 0.0;
			};

			stats.errorBefore = accumulate(/*move*/ true);
			std::vector<V3> previous(positionCount);
			for (uint32_t iteration = 0; iteration < std::max(1u, settings.iterations); ++iteration)
			{
				if (iteration > 0)
				{
					(void)accumulate(/*move*/ true);
				}
				previous = current;
				constexpr float kDamping{ 0.7f };
				for (uint32_t c = 0; c < positionCount; ++c)
				{
					if (movable[c] == 0 || !(denominator[c] > 0.0f))
					{
						continue;
					}
					V3 next{ Sub(current[c], Scale(numerator[c], kDamping / denominator[c])) };
					const V3 displacement{ Sub(next, original[c]) };
					const float length{ Length(displacement) };
					if (length > settings.maxMove)
					{
						next = Add(original[c], Scale(displacement, settings.maxMove / length));
					}
					current[c] = next;
				}
				// 裏返った三角形の角は前の位置へ戻す(戻した角を含む他の三角形は次の反復で見直す)。
				for (size_t t = 0; t < triangleCount; ++t)
				{
					const uint32_t c[3]{ canonicalOf[t * 3], canonicalOf[t * 3 + 1], canonicalOf[t * 3 + 2] };
					const V3 cross{ Cross(Sub(current[c[1]], current[c[0]]), Sub(current[c[2]], current[c[0]])) };
					if (Dot(cross, faceNormal[t]) < 0.0f)
					{
						for (const uint32_t k : c)
						{
							current[k] = previous[k];
						}
					}
				}
			}
			stats.errorAfter = accumulate(/*move*/ false);

			// 動かした位置の頂点を複製して付け替える(同じ位置の複製 = 継ぎ目の頂点は同じ新しい代表)。
			std::vector<uint32_t> replacement(mesh.vertices.size(), kNoVertex);
			std::vector<uint32_t> newCanonical(positionCount, kNoVertex);
			for (size_t i = 0; i < indices.size(); ++i)
			{
				const uint32_t v{ indices[i] };
				const uint32_t c{ canonicalOf[i] };
				if (movable[c] == 0)
				{
					continue;
				}
				const V3 displacement{ Sub(current[c], original[c]) };
				const float length{ Length(displacement) };
				if (!(length > 1.0e-7f))
				{
					continue;
				}
				if (replacement[v] == kNoVertex)
				{
					StaticMeshVertex vertex{ mesh.vertices[v] };
					vertex.position[0] = current[c].x;
					vertex.position[1] = current[c].y;
					vertex.position[2] = current[c].z;
					const uint32_t index{ static_cast<uint32_t>(mesh.vertices.size()) };
					mesh.vertices.push_back(vertex);
					if (!mesh.vertexAttributes.empty())
					{
						const StaticMeshVertexAttributes attributes{ mesh.vertexAttributes[v] };
						mesh.vertexAttributes.push_back(attributes);
					}
					if (newCanonical[c] == kNoVertex)
					{
						newCanonical[c] = index;
						++stats.movedPositions;
						stats.maxMove = std::max(stats.maxMove, length);
						stats.moveSum += static_cast<double>(length);
					}
					positionRemap.push_back(newCanonical[c]);
					if (appendedFrom != nullptr)
					{
						appendedFrom->push_back(v);
					}
					replacement.push_back(kNoVertex);
					replacement[v] = index;
					++stats.appendedVertices;
				}
				indices[i] = replacement[v];
			}
			return stats;
		}
	}

	PositionFitStats FitVertexPositions(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
		const std::vector<unsigned char>& openBorder, const std::vector<uint32_t>& sourceTriangles, std::vector<uint32_t>& indices,
		const PositionFitSettings& settings, std::vector<uint32_t>* const appendedFrom)
	{
		return wedge_resolve::FitVertexPositionsImpl(mesh, positionRemap, lock, openBorder, sourceTriangles, indices, settings, appendedFrom);
	}
}
