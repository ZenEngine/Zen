#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/MeshCook.products.generated.h> // ProductTraits<MeshProduct>::kVersion
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Math/MathUtility.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

// 主ビューの三角形の超過の帰属(MeshletCookQuality.md §17。合否なし・opt-in):
//   (1) DISABLED_LocalVsCumulative*: 段ごと・グループごとに、ローカル誤差(簡約の返り値 = 段の誤差)と累積誤差、その形の項と属性の項の推定、
//       実際の距離(直前の段の面 / LOD0 の面との両方向の標本距離)と法線の角度を並べる。
//   (2) DISABLED_VisibleDumpByAsset: 実行時の可視リストの書き出し(stats.Meshlet.DumpVisible)を cook 済みの資産へ対応づけ、資産ごと・
//       インスタンスごとの描画量を CSV に書く(距離の集計は scratchpad の Python)。
// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletErrorAttribution.*
namespace zen::test
{
	namespace error_attribution
	{
		struct V3 final
		{
			double x, y, z;
		};
		[[nodiscard]] V3 Sub(const V3& a, const V3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		[[nodiscard]] V3 Add(const V3& a, const V3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		[[nodiscard]] V3 Mul(const V3& a, const double s) { return { a.x * s, a.y * s, a.z * s }; }
		[[nodiscard]] double Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		[[nodiscard]] V3 Cross(const V3& a, const V3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		[[nodiscard]] double Length(const V3& a) { return std::sqrt(Dot(a, a)); }
		[[nodiscard]] V3 NormalizedOrZero(const V3& a)
		{
			const double l{ Length(a) };
			return l > 1.0e-20 ? Mul(a, 1.0 / l) : V3{ 0.0, 0.0, 0.0 };
		}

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

		// 三角形 abc 上の p の最近点(Ericson "Real-Time Collision Detection" 5.1.5)。最近点 = a·u + b·v + c·w。
		struct Closest final
		{
			double distanceSq{ DBL_MAX };
			double u{ 1.0 }, v{ 0.0 }, w{ 0.0 };
		};
		[[nodiscard]] Closest ClosestOnTriangle(const V3& p, const V3& a, const V3& b, const V3& c)
		{
			const V3 ab{ Sub(b, a) }, ac{ Sub(c, a) }, ap{ Sub(p, a) };
			const auto make = [&](const double v, const double w)
			{
				const V3 q{ Add(a, Add(Mul(ab, v), Mul(ac, w))) };
				const V3 d{ Sub(p, q) };
				return Closest{ Dot(d, d), 1.0 - v - w, v, w };
			};
			const double d1{ Dot(ab, ap) }, d2{ Dot(ac, ap) };
			if (d1 <= 0.0 && d2 <= 0.0)
			{
				return make(0.0, 0.0);
			}
			const V3 bp{ Sub(p, b) };
			const double d3{ Dot(ab, bp) }, d4{ Dot(ac, bp) };
			if (d3 >= 0.0 && d4 <= d3)
			{
				return make(1.0, 0.0);
			}
			const double vc{ d1 * d4 - d3 * d2 };
			if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
			{
				return make(d1 / (d1 - d3), 0.0);
			}
			const V3 cp{ Sub(p, c) };
			const double d5{ Dot(ab, cp) }, d6{ Dot(ac, cp) };
			if (d6 >= 0.0 && d5 <= d6)
			{
				return make(0.0, 1.0);
			}
			const double vb{ d5 * d2 - d1 * d6 };
			if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
			{
				return make(0.0, d2 / (d2 - d6));
			}
			const double va{ d3 * d6 - d5 * d4 };
			if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
			{
				const double t{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) };
				return make(1.0 - t, t);
			}
			const double denom{ 1.0 / (va + vb + vc) };
			return make(vb * denom, vc * denom);
		}

		// 三角形の集合(mesh.vertices の index の 3 つ組)の一様格子。最近傍(と、面の向きが同じ側の最近傍)を返す。
		class TriangleGrid final
		{
		public:
			struct Hit final
			{
				uint32_t triangle{ 0xFFFFFFFFu };
				Closest closest{};
			};

			TriangleGrid(const RenderMeshData& mesh, const std::vector<uint32_t>& indices) : _mesh{ mesh }, _indices{ indices }
			{
				const size_t triangles{ indices.size() / 3 };
				_faceNormals.resize(triangles);
				V3 lo{ DBL_MAX, DBL_MAX, DBL_MAX }, hi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
				for (size_t t = 0; t < triangles; ++t)
				{
					const V3 a{ PositionOf(mesh, indices[t * 3]) }, b{ PositionOf(mesh, indices[t * 3 + 1]) }, c{ PositionOf(mesh, indices[t * 3 + 2]) };
					_faceNormals[t] = NormalizedOrZero(Cross(Sub(b, a), Sub(c, a)));
					for (const V3& p : { a, b, c })
					{
						lo = { std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) };
						hi = { std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z) };
					}
				}
				if (triangles == 0)
				{
					return;
				}
				_lo = lo;
				const double ext[3]{ std::max(hi.x - lo.x, 1.0e-6), std::max(hi.y - lo.y, 1.0e-6), std::max(hi.z - lo.z, 1.0e-6) };
				double cell{ std::cbrt(ext[0] * ext[1] * ext[2] / std::max<double>(1.0, 2.0 * static_cast<double>(triangles))) };
				cell = std::max(cell, std::max({ ext[0], ext[1], ext[2] }) / 64.0);
				_cell = cell;
				for (uint32_t k = 0; k < 3; ++k)
				{
					_dims[k] = std::clamp<int32_t>(static_cast<int32_t>(std::ceil(ext[k] / cell)), 1, 64);
				}
				_cellStart.assign(static_cast<size_t>(_dims[0]) * _dims[1] * _dims[2] + 1, 0);
				// 2 回走査(数えて詰める)= セルごとの vector を持たない(メモリを抑える)。
				for (uint32_t pass = 0; pass < 2; ++pass)
				{
					std::vector<uint32_t> cursor{};
					if (pass == 1)
					{
						for (size_t i = 1; i < _cellStart.size(); ++i)
						{
							_cellStart[i] += _cellStart[i - 1];
						}
						_cellItems.resize(_cellStart.back());
						cursor.assign(_cellStart.begin(), _cellStart.end() - 1);
					}
					for (uint32_t t = 0; t < triangles; ++t)
					{
						V3 tlo{ DBL_MAX, DBL_MAX, DBL_MAX }, thi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
						for (uint32_t c = 0; c < 3; ++c)
						{
							const V3 p{ PositionOf(mesh, indices[t * 3 + c]) };
							tlo = { std::min(tlo.x, p.x), std::min(tlo.y, p.y), std::min(tlo.z, p.z) };
							thi = { std::max(thi.x, p.x), std::max(thi.y, p.y), std::max(thi.z, p.z) };
						}
						const std::array<int32_t, 3> a{ CellOf(tlo) }, b{ CellOf(thi) };
						for (int32_t z = a[2]; z <= b[2]; ++z)
						{
							for (int32_t y = a[1]; y <= b[1]; ++y)
							{
								for (int32_t x = a[0]; x <= b[0]; ++x)
								{
									const size_t cellIndex{ Index(x, y, z) };
									if (pass == 0)
									{
										++_cellStart[cellIndex + 1];
									}
									else
									{
										_cellItems[cursor[cellIndex]++] = t;
									}
								}
							}
						}
					}
				}
			}

			[[nodiscard]] size_t TriangleCount() const { return _indices.size() / 3; }
			[[nodiscard]] const V3& FaceNormal(const uint32_t t) const { return _faceNormals[t]; }

			// facing が非 null なら、面の法線が facing と同じ側(内積 > 0)の三角形だけを相手にする。
			[[nodiscard]] Hit Nearest(const V3& p, const V3* const facing = nullptr) const
			{
				Hit best{};
				if (_indices.empty())
				{
					return best;
				}
				const std::array<int32_t, 3> c{ CellOf(p) };
				const int32_t maxRing{ std::max({ _dims[0], _dims[1], _dims[2] }) };
				for (int32_t r = 0; r <= maxRing; ++r)
				{
					const double ringMin{ std::max(0.0, static_cast<double>(r - 1)) * _cell };
					if (best.triangle != 0xFFFFFFFFu && std::sqrt(best.closest.distanceSq) <= ringMin)
					{
						break;
					}
					for (int32_t z = c[2] - r; z <= c[2] + r; ++z)
					{
						for (int32_t y = c[1] - r; y <= c[1] + r; ++y)
						{
							for (int32_t x = c[0] - r; x <= c[0] + r; ++x)
							{
								if (std::max({ std::abs(x - c[0]), std::abs(y - c[1]), std::abs(z - c[2]) }) != r)
								{
									continue;
								}
								if (x < 0 || y < 0 || z < 0 || x >= _dims[0] || y >= _dims[1] || z >= _dims[2])
								{
									continue;
								}
								const size_t cellIndex{ Index(x, y, z) };
								for (uint32_t i = _cellStart[cellIndex]; i < _cellStart[cellIndex + 1]; ++i)
								{
									const uint32_t t{ _cellItems[i] };
									if (facing != nullptr && Dot(*facing, _faceNormals[t]) <= 0.0)
									{
										continue;
									}
									const Closest q{ ClosestOnTriangle(p, PositionOf(_mesh, _indices[t * 3]), PositionOf(_mesh, _indices[t * 3 + 1]),
										PositionOf(_mesh, _indices[t * 3 + 2])) };
									if (q.distanceSq < best.closest.distanceSq)
									{
										best.triangle = t;
										best.closest = q;
									}
								}
							}
						}
					}
				}
				return best;
			}

			// 最近点で補間した頂点法線。
			[[nodiscard]] V3 InterpolatedNormal(const Hit& hit) const
			{
				const uint32_t* const tri{ &_indices[static_cast<size_t>(hit.triangle) * 3] };
				return NormalizedOrZero(Add(Add(Mul(NormalOf(_mesh, tri[0]), hit.closest.u), Mul(NormalOf(_mesh, tri[1]), hit.closest.v)),
					Mul(NormalOf(_mesh, tri[2]), hit.closest.w)));
			}

		private:
			[[nodiscard]] std::array<int32_t, 3> CellOf(const V3& p) const
			{
				const double d[3]{ p.x - _lo.x, p.y - _lo.y, p.z - _lo.z };
				std::array<int32_t, 3> out{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					out[k] = std::clamp<int32_t>(static_cast<int32_t>(std::floor(d[k] / _cell)), 0, _dims[k] - 1);
				}
				return out;
			}
			[[nodiscard]] size_t Index(const int32_t x, const int32_t y, const int32_t z) const
			{
				return (static_cast<size_t>(z) * static_cast<size_t>(_dims[1]) + static_cast<size_t>(y)) * static_cast<size_t>(_dims[0])
					+ static_cast<size_t>(x);
			}

			const RenderMeshData& _mesh;
			const std::vector<uint32_t>& _indices;
			std::vector<V3> _faceNormals{};
			V3 _lo{ 0.0, 0.0, 0.0 };
			double _cell{ 1.0 };
			int32_t _dims[3]{ 1, 1, 1 };
			std::vector<uint32_t> _cellStart{};
			std::vector<uint32_t> _cellItems{};
		};

		// from の標本(三角形を間引いて 1 枚 7 点 = 頂点・辺の中点・重心。最大 maxSamples 点)から to の面までの距離と、法線の角度
		// (同じ向きの面の最近点で補間した法線との角度。薄い板の裏面を拾わない)。
		struct DirectedStats final
		{
			std::vector<double> distances{};
			std::vector<double> anglesDeg{};
		};
		void MeasureDirected(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const TriangleGrid& to, const size_t maxSamples,
			DirectedStats& out)
		{
			const size_t triangles{ from.size() / 3 };
			if (triangles == 0 || to.TriangleCount() == 0)
			{
				return;
			}
			const size_t stride{ std::max<size_t>(1, triangles * 7 / maxSamples + 1) };
			static constexpr double kBary[7][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5, 0.5, 0 }, { 0, 0.5, 0.5 }, { 0.5, 0, 0.5 },
				{ 1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0 } };
			for (size_t t = 0; t < triangles; t += stride)
			{
				const uint32_t ia{ from[t * 3] }, ib{ from[t * 3 + 1] }, ic{ from[t * 3 + 2] };
				const V3 a{ PositionOf(mesh, ia) }, b{ PositionOf(mesh, ib) }, c{ PositionOf(mesh, ic) };
				const V3 face{ NormalizedOrZero(Cross(Sub(b, a), Sub(c, a))) };
				const V3 na{ NormalOf(mesh, ia) }, nb{ NormalOf(mesh, ib) }, nc{ NormalOf(mesh, ic) };
				for (const auto& w : kBary)
				{
					const V3 p{ Add(Add(Mul(a, w[0]), Mul(b, w[1])), Mul(c, w[2])) };
					const TriangleGrid::Hit hit{ to.Nearest(p) };
					if (hit.triangle == 0xFFFFFFFFu)
					{
						continue;
					}
					out.distances.push_back(std::sqrt(hit.closest.distanceSq));
					if (Dot(face, face) > 0.5)
					{
						const TriangleGrid::Hit facingHit{ to.Nearest(p, &face) };
						if (facingHit.triangle != 0xFFFFFFFFu)
						{
							const V3 n{ NormalizedOrZero(Add(Add(Mul(na, w[0]), Mul(nb, w[1])), Mul(nc, w[2]))) };
							const double cosine{ std::clamp(Dot(n, to.InterpolatedNormal(facingHit)), -1.0, 1.0) };
							out.anglesDeg.push_back(static_cast<double>(Math::RadiansToDegrees(static_cast<float>(std::acos(cosine)))));
						}
					}
				}
			}
		}

		[[nodiscard]] double Percentile(std::vector<double> v, const double q)
		{
			if (v.empty())
			{
				return 0.0;
			}
			const size_t k{ std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size()))) };
			std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
			return v[k];
		}
		[[nodiscard]] double MaxOf(const std::vector<double>& v) { return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end()); }
		[[nodiscard]] double MeanOf(const std::vector<double>& v)
		{
			double s{ 0.0 };
			for (const double x : v)
			{
				s += x;
			}
			return v.empty() ? 0.0 : s / static_cast<double>(v.size());
		}

		// 簡約の属性(重み付き。BuildMeshlets の BuildExtendedSimplifyAttributes と同じ並び = 法線 3・UV0 2・[色 4]・[UV1 2])。
		struct WeightedAttributes final
		{
			uint32_t count{ 0 };
			std::vector<float> values{};
			[[nodiscard]] const float* Of(const uint32_t v) const { return &values[static_cast<size_t>(v) * count]; }
		};
		[[nodiscard]] WeightedAttributes BuildWeightedAttributes(const RenderMeshData& mesh, const MeshletBuildOptions& options)
		{
			WeightedAttributes out{};
			const bool extended{ !mesh.vertexAttributes.empty() && mesh.vertexAttributes.size() == mesh.vertices.size() };
			const bool color{ extended && (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
			const bool uv1{ extended && (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
			out.count = 5u + (color ? 4u : 0u) + (uv1 ? 2u : 0u);
			out.values.reserve(mesh.vertices.size() * out.count);
			for (size_t v = 0; v < mesh.vertices.size(); ++v)
			{
				const StaticMeshVertex& vertex{ mesh.vertices[v] };
				for (uint32_t k = 0; k < 3; ++k)
				{
					out.values.push_back(vertex.normal[k] * options.normalAttributeWeight);
				}
				out.values.push_back(vertex.uv[0] * options.uv0AttributeWeight);
				out.values.push_back(vertex.uv[1] * options.uv0AttributeWeight);
				if (color)
				{
					for (const uint8_t channel : mesh.vertexAttributes[v].color0)
					{
						out.values.push_back(static_cast<float>(channel) / 255.0f * options.colorAttributeWeight);
					}
				}
				if (uv1)
				{
					out.values.push_back(mesh.vertexAttributes[v].uv1[0] * options.uv1AttributeWeight);
					out.values.push_back(mesh.vertexAttributes[v].uv1[1] * options.uv1AttributeWeight);
				}
			}
			return out;
		}

		// 簡約の返り値の形の項と属性の項の推定(meshoptimizer 1.3 の simplifier.cpp の定義に合わせた再計算。§17.1):
		//   位置: 入力の位置ごとの面の二次形式(平面の距離の 2 乗 × √面積 の和 ÷ √面積 の和)を、潰れた先の位置で評価し、行き先の位置ごとに足して正規化。
		//   属性: 入力のウェッジごとの属性の二次形式(面積 × (面の線形補間を行き先の位置へ延長した値 − 行き先の属性)^2 の和。正規化しない)。
		//   行き先 = 出力に残る位置ならそれ自身、消えた位置は出力の最近傍の三角形の重心座標が最大の角(縮約の連鎖の近似)。
		//   返り値の推定 = sqrt(max over 行き先の位置(位置の項 + 属性の項))。項ごとの最大も返す。単位は長さ(属性の項は √(面積) × 属性の差)。
		struct ErrorSplit final
		{
			double estimate{ 0.0 };
			double position{ 0.0 };     // 位置の項の最大(長さ)
			double attributes{ 0.0 };   // 属性の項の最大(全属性)
			double normals{ 0.0 };      // 属性の項のうち法線の成分だけの最大
			double attributeShare{ 0.0 }; // 推定の最大を与えた位置での 属性 / (位置 + 属性)(2 乗の比)
			double normalShare{ 0.0 };    // 同じ位置での 法線 / (位置 + 属性)
		};
		[[nodiscard]] ErrorSplit EstimateErrorSplit(const RenderMeshData& mesh, const WeightedAttributes& attributes, const std::vector<uint32_t>& input,
			const std::vector<uint32_t>& output, const TriangleGrid& outputGrid, const std::vector<uint32_t>& positionOf)
		{
			ErrorSplit split{};
			// 出力に残る位置(代表)とウェッジ。
			std::unordered_map<uint32_t, uint32_t> outputPositions{}; // 代表 → 出力のウェッジの 1 つ
			std::unordered_map<uint32_t, uint8_t> outputWedges{};
			for (const uint32_t v : output)
			{
				outputPositions.emplace(positionOf[v], v);
				outputWedges.emplace(v, 1);
			}
			struct Accumulator final
			{
				double q{ 0.0 }, w{ 0.0 }, attr{ 0.0 }, normal{ 0.0 };
			};
			std::unordered_map<uint32_t, Accumulator> byDestination{}; // 行き先の位置(代表)ごと
			// 入力の位置ごとの三角形、ウェッジごとの三角形。
			std::unordered_map<uint32_t, std::vector<uint32_t>> trianglesOfPosition{}, trianglesOfWedge{};
			const size_t triangles{ input.size() / 3 };
			for (uint32_t t = 0; t < triangles; ++t)
			{
				for (uint32_t c = 0; c < 3; ++c)
				{
					trianglesOfPosition[positionOf[input[t * 3 + c]]].push_back(t);
					trianglesOfWedge[input[t * 3 + c]].push_back(t);
				}
			}
			// 行き先: ウェッジ u の位置が残るなら同じ位置(ウェッジも残ればそれ自身、残らなければ最近傍の三角形の同じ位置の角)、残らなければ最近傍の三角形の
			// 重心座標が最大の角。
			const auto destinationOf = [&](const uint32_t u) -> uint32_t
			{
				if (outputWedges.contains(u))
				{
					return u;
				}
				const V3 p{ PositionOf(mesh, u) };
				const TriangleGrid::Hit hit{ outputGrid.Nearest(p) };
				if (hit.triangle == 0xFFFFFFFFu)
				{
					return u;
				}
				const uint32_t* const tri{ &output[static_cast<size_t>(hit.triangle) * 3] };
				if (const auto it{ outputPositions.find(positionOf[u]) }; it != outputPositions.end())
				{
					for (uint32_t c = 0; c < 3; ++c)
					{
						if (positionOf[tri[c]] == positionOf[u])
						{
							return tri[c];
						}
					}
					return it->second;
				}
				const double bary[3]{ hit.closest.u, hit.closest.v, hit.closest.w };
				const uint32_t corner{ bary[0] >= bary[1] && bary[0] >= bary[2] ? 0u : (bary[1] >= bary[2] ? 1u : 2u) };
				return tri[corner];
			};
			std::unordered_map<uint32_t, uint32_t> destinationOfWedge{};
			for (const auto& [u, tris] : trianglesOfWedge)
			{
				destinationOfWedge[u] = destinationOf(u);
			}
			// 位置の項(位置ごと。代表のウェッジの行き先の位置へ)。
			for (const auto& [position, tris] : trianglesOfPosition)
			{
				uint32_t someWedge{ 0 };
				for (const uint32_t c : { input[tris.front() * 3], input[tris.front() * 3 + 1], input[tris.front() * 3 + 2] })
				{
					if (positionOf[c] == position)
					{
						someWedge = c;
					}
				}
				const uint32_t destinationWedge{ destinationOfWedge[someWedge] };
				const V3 target{ PositionOf(mesh, destinationWedge) };
				Accumulator& acc{ byDestination[positionOf[destinationWedge]] };
				for (const uint32_t t : tris)
				{
					const V3 a{ PositionOf(mesh, input[t * 3]) }, b{ PositionOf(mesh, input[t * 3 + 1]) }, c{ PositionOf(mesh, input[t * 3 + 2]) };
					const V3 cross{ Cross(Sub(b, a), Sub(c, a)) };
					const double area{ 0.5 * Length(cross) };
					if (area <= 0.0)
					{
						continue;
					}
					const V3 n{ Mul(cross, 1.0 / (2.0 * area)) };
					const double distance{ Dot(n, Sub(target, a)) };
					const double weight{ std::sqrt(area) };
					acc.q += weight * distance * distance;
					acc.w += weight;
				}
			}
			// 属性の項(ウェッジごと)。
			for (const auto& [u, tris] : trianglesOfWedge)
			{
				const uint32_t destinationWedge{ destinationOfWedge[u] };
				const V3 target{ PositionOf(mesh, destinationWedge) };
				const float* const targetAttributes{ attributes.Of(destinationWedge) };
				Accumulator& acc{ byDestination[positionOf[destinationWedge]] };
				for (const uint32_t t : tris)
				{
					const uint32_t i0{ input[t * 3] }, i1{ input[t * 3 + 1] }, i2{ input[t * 3 + 2] };
					const V3 p0{ PositionOf(mesh, i0) }, v0{ Sub(PositionOf(mesh, i1), p0) }, v1{ Sub(PositionOf(mesh, i2), p0) };
					const double area{ 0.5 * Length(Cross(v0, v1)) };
					const double d00{ Dot(v0, v0) }, d01{ Dot(v0, v1) }, d11{ Dot(v1, v1) };
					const double denom{ d00 * d11 - d01 * d01 };
					if (area <= 0.0 || denom <= 0.0)
					{
						continue;
					}
					const V3 v2{ Sub(target, p0) };
					const double d20{ Dot(v2, v0) }, d21{ Dot(v2, v1) };
					const double bv{ (d11 * d20 - d01 * d21) / denom }, bw{ (d00 * d21 - d01 * d20) / denom }, bu{ 1.0 - bv - bw };
					const float* const a0{ attributes.Of(i0) };
					const float* const a1{ attributes.Of(i1) };
					const float* const a2{ attributes.Of(i2) };
					for (uint32_t k = 0; k < attributes.count; ++k)
					{
						const double e{ a0[k] * bu + a1[k] * bv + a2[k] * bw - targetAttributes[k] };
						acc.attr += area * e * e;
						if (k < 3)
						{
							acc.normal += area * e * e;
						}
					}
				}
			}
			double bestTotal{ -1.0 };
			for (const auto& [position, acc] : byDestination)
			{
				const double pos{ acc.w > 0.0 ? acc.q / acc.w : 0.0 };
				const double total{ pos + acc.attr };
				split.position = std::max(split.position, pos);
				split.attributes = std::max(split.attributes, acc.attr);
				split.normals = std::max(split.normals, acc.normal);
				if (total > bestTotal)
				{
					bestTotal = total;
					split.attributeShare = total > 0.0 ? acc.attr / total : 0.0;
					split.normalShare = total > 0.0 ? acc.normal / total : 0.0;
				}
			}
			split.estimate = std::sqrt(std::max(bestTotal, 0.0));
			split.position = std::sqrt(split.position);
			split.attributes = std::sqrt(split.attributes);
			split.normals = std::sqrt(split.normals);
			return split;
		}

		[[nodiscard]] std::string GuidHexOf(const std::filesystem::path& path)
		{
			std::ifstream file{ path, std::ios::binary };
			unsigned char head[32]{};
			if (!file.read(reinterpret_cast<char*>(head), sizeof(head)))
			{
				return {};
			}
			std::string hex{};
			for (uint32_t i = 16; i < 32; ++i)
			{
				char buf[4]{};
				std::snprintf(buf, sizeof(buf), "%02x", head[i]);
				hex += buf;
			}
			return hex;
		}

		// cook 済みの StaticMesh(現行 schema)と元の資産(Assets/ の .znasset。GUID で対応)。
		struct CookedEntry final
		{
			std::filesystem::path cooked{};
			std::string hex{};
			uint64_t lod0Triangles{ 0 };
			uint32_t clusters{ 0 };
			bool paged{ false };
			bool foliage{ false };
			float boundsMin[3]{};
			float boundsMax[3]{};
		};
		struct CookedCatalog final
		{
			std::vector<CookedEntry> entries{};
			std::map<std::string, std::filesystem::path> sourceOf{};
		};
		// assetsDirOverride = 元の資産の置き場(空 = cookedDir の 2 つ上の Assets = Samples/Sandbox の配置)。
		[[nodiscard]] CookedCatalog CollectCookedCatalog(const std::filesystem::path& cookedDir, const std::filesystem::path& assetsDirOverride = {})
		{
			CookedCatalog out{};
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
			{
				if (entry.path().extension() != L".znasset")
				{
					continue;
				}
				const std::u8string path{ entry.path().u8string() };
				const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
				if (!header || header->assetTypeId != AssetTypeIds::kStaticMesh || header->schemaVersion != ProductTraits<MeshProduct>::kVersion)
				{
					continue;
				}
				LoadedRenderMesh loaded{};
				if (!ReadMeshAssetFile(path.c_str(), loaded))
				{
					continue;
				}
				CookedEntry e{};
				e.cooked = entry.path();
				e.hex = GuidHexOf(entry.path());
				e.paged = loaded.view.streaming.paged;
				e.lod0Triangles = e.paged ? loaded.view.streaming.lod0TriangleCount : loaded.view.indices.size() / 3;
				e.clusters = e.paged ? loaded.view.streaming.clusterCount : static_cast<uint32_t>(loaded.view.meshlets.size());
				e.foliage = !loaded.view.foliage.empty();
				e.boundsMin[0] = loaded.view.boundsMin.GetX();
				e.boundsMin[1] = loaded.view.boundsMin.GetY();
				e.boundsMin[2] = loaded.view.boundsMin.GetZ();
				e.boundsMax[0] = loaded.view.boundsMax.GetX();
				e.boundsMax[1] = loaded.view.boundsMax.GetY();
				e.boundsMax[2] = loaded.view.boundsMax.GetZ();
				out.entries.push_back(e);
			}
			std::sort(out.entries.begin(), out.entries.end(), [](const CookedEntry& a, const CookedEntry& b) { return a.lod0Triangles > b.lod0Triangles; });
			const std::filesystem::path assetsDir{ assetsDirOverride.empty() ? cookedDir.parent_path().parent_path() / "Assets" : assetsDirOverride };
			std::error_code ec{};
			for (std::filesystem::recursive_directory_iterator it{ assetsDir, ec }, end{}; it != end; it.increment(ec))
			{
				if (ec || !it->is_regular_file() || it->path().extension() != L".znasset")
				{
					continue;
				}
				const std::u8string path{ it->path().u8string() };
				const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
				if (header && header->assetTypeId == AssetTypeIds::kStaticMesh)
				{
					out.sourceOf[GuidHexOf(it->path())] = it->path();
				}
			}
			return out;
		}

		// cook と同じ入力(元の資産の取り込み済みジオメトリ)から cook し直す(cook ホストの slot remap / 接線は簡約に効かないので省く)。
		[[nodiscard]] bool RecookFromSource(const std::filesystem::path& source, const bool foliage, RenderMeshData& mesh, MeshletBuildDiagnostics* diagnostics)
		{
			const std::u8string sourcePath{ source.u8string() };
			if (!ReadImportedMeshGeometryFromAsset(sourcePath.c_str(), mesh) || mesh.vertices.empty() || mesh.indices.empty())
			{
				return false;
			}
			MeshletBuildOptions options{};
			options.aggregateGeometry = foliage;
			options.diagnostics = diagnostics;
			BuildMeshlets(mesh, options);
			return true;
		}

		[[nodiscard]] uint32_t TriangleCountOf(const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFFu; }

		void AppendClusterTriangles(const RenderMeshData& mesh, const uint32_t m, std::vector<uint32_t>& out)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			const uint32_t triCount{ TriangleCountOf(meshlet) };
			for (uint32_t t = 0; t < triCount; ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				for (uint32_t k = 0; k < 3; ++k)
				{
					out.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
				}
			}
		}

		// 位置の代表(同じ座標のビット列 = 同じ代表)。
		[[nodiscard]] std::vector<uint32_t> BuildPositionRepresentatives(const RenderMeshData& mesh)
		{
			std::vector<uint32_t> out(mesh.vertices.size());
			std::unordered_map<std::string, uint32_t> seen{};
			seen.reserve(mesh.vertices.size());
			for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
			{
				const std::string key{ reinterpret_cast<const char*>(mesh.vertices[v].position), sizeof(float) * 3 };
				out[v] = seen.emplace(key, v).first->second;
			}
			return out;
		}

		// グループごとの記録(§17.1 の表の 1 行の元)。距離は長さ(資産の単位)。
		struct GroupRecord final
		{
			uint32_t level{ 0 }; // 発行した段(= group.level + 1)
			double radius{ 0.0 };
			double local{ 0.0 };      // 段の誤差 = group.error − max(子の lodError)
			double cumulative{ 0.0 }; // group.error
			ErrorSplit split{};
			double prevOutToIn99{ 0.0 }, prevInToOut99{ 0.0 }, prevMax{ 0.0 };
			double lod0OutToIn99{ 0.0 }, lod0InToOut99{ 0.0 }, lod0Max{ 0.0 };
			double prevAngle99{ 0.0 }, prevAngleMean{ 0.0 }, lod0Angle99{ 0.0 }, lod0AngleMean{ 0.0 };
			double regionTriangles{ 0.0 };
			double center[3]{ 0.0, 0.0, 0.0 }; // §47: グループの鍵(feat.csv と突き合わせる)
		};

		constexpr size_t kSamplesPerDirection{ 3000 };

		// 1 メッシュを cook し直して全グループの記録を作る。
		[[nodiscard]] std::vector<GroupRecord> AuditMesh(RenderMeshData& mesh)
		{
			std::vector<GroupRecord> records{};
			const MeshletBuildOptions defaults{};
			const WeightedAttributes attributes{ BuildWeightedAttributes(mesh, defaults) };
			const std::vector<uint32_t> positionOf{ BuildPositionRepresentatives(mesh) };
			const uint32_t lod0Count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
			// LOD0 の三角形(通し番号)とクラスタごとの区画(LOD0 の三角形の番号の列)。区画は段ごとに LOD0 を分割する。
			std::vector<uint32_t> lod0Indices{};
			std::vector<std::vector<uint32_t>> region(mesh.meshlets.size());
			for (uint32_t m = 0; m < lod0Count; ++m)
			{
				const uint32_t first{ static_cast<uint32_t>(lod0Indices.size() / 3) };
				AppendClusterTriangles(mesh, m, lod0Indices);
				const uint32_t last{ static_cast<uint32_t>(lod0Indices.size() / 3) };
				for (uint32_t t = first; t < last; ++t)
				{
					region[m].push_back(t);
				}
			}
			std::vector<uint32_t> regionIndices{};
			for (uint32_t g = 0; g < mesh.dagGroups.size(); ++g)
			{
				const MeshletDagGroup& group{ mesh.dagGroups[g] };
				GroupRecord r{};
				r.level = group.level + 1;
				r.radius = group.radius;
				r.cumulative = group.error;
				r.center[0] = group.center[0];
				r.center[1] = group.center[1];
				r.center[2] = group.center[2];
				float maxChild{ 0.0f };
				std::vector<uint32_t> input{};
				std::vector<uint32_t> regionTriangles{};
				for (const uint32_t member : group.members)
				{
					maxChild = std::max(maxChild, mesh.meshletCullInfo[member].lodError);
					AppendClusterTriangles(mesh, member, input);
					regionTriangles.insert(regionTriangles.end(), region[member].begin(), region[member].end());
					region[member].clear();
					region[member].shrink_to_fit();
				}
				r.local = static_cast<double>(group.error) - static_cast<double>(maxChild);
				std::vector<uint32_t> output{};
				std::vector<uint32_t> outputCluster{}; // 出力の三角形ごとの発行クラスタ
				for (const uint32_t generated : group.generated)
				{
					AppendClusterTriangles(mesh, generated, output);
					outputCluster.resize(output.size() / 3, generated);
				}
				regionIndices.clear();
				for (const uint32_t t : regionTriangles)
				{
					regionIndices.insert(regionIndices.end(), { lod0Indices[t * 3], lod0Indices[t * 3 + 1], lod0Indices[t * 3 + 2] });
				}
				r.regionTriangles = static_cast<double>(regionTriangles.size());
				const TriangleGrid outputGrid{ mesh, output };
				// 区画を発行クラスタへ分ける(LOD0 の三角形の重心の最近傍の出力三角形のクラスタ)。
				for (const uint32_t t : regionTriangles)
				{
					const V3 a{ PositionOf(mesh, lod0Indices[t * 3]) }, b{ PositionOf(mesh, lod0Indices[t * 3 + 1]) }, c{ PositionOf(mesh, lod0Indices[t * 3 + 2]) };
					const TriangleGrid::Hit hit{ outputGrid.Nearest(Mul(Add(Add(a, b), c), 1.0 / 3.0)) };
					const uint32_t owner{ hit.triangle != 0xFFFFFFFFu ? outputCluster[hit.triangle] : group.generated.front() };
					region[owner].push_back(t);
				}
				// 直前の段(入力)との両方向。
				{
					const TriangleGrid inputGrid{ mesh, input };
					DirectedStats outToIn{}, inToOut{};
					MeasureDirected(mesh, output, inputGrid, kSamplesPerDirection, outToIn);
					MeasureDirected(mesh, input, outputGrid, kSamplesPerDirection, inToOut);
					r.prevOutToIn99 = Percentile(outToIn.distances, 0.99);
					r.prevInToOut99 = Percentile(inToOut.distances, 0.99);
					r.prevMax = std::max(MaxOf(outToIn.distances), MaxOf(inToOut.distances));
					std::vector<double> angles{ outToIn.anglesDeg };
					angles.insert(angles.end(), inToOut.anglesDeg.begin(), inToOut.anglesDeg.end());
					r.prevAngle99 = Percentile(angles, 0.99);
					r.prevAngleMean = MeanOf(angles);
					r.split = EstimateErrorSplit(mesh, attributes, input, output, outputGrid, positionOf);
				}
				// LOD0 の区画との両方向。
				{
					const TriangleGrid regionGrid{ mesh, regionIndices };
					DirectedStats outToRegion{}, regionToOut{};
					MeasureDirected(mesh, output, regionGrid, kSamplesPerDirection, outToRegion);
					MeasureDirected(mesh, regionIndices, outputGrid, kSamplesPerDirection, regionToOut);
					r.lod0OutToIn99 = Percentile(outToRegion.distances, 0.99);
					r.lod0InToOut99 = Percentile(regionToOut.distances, 0.99);
					r.lod0Max = std::max(MaxOf(outToRegion.distances), MaxOf(regionToOut.distances));
					std::vector<double> angles{ outToRegion.anglesDeg };
					angles.insert(angles.end(), regionToOut.anglesDeg.begin(), regionToOut.anglesDeg.end());
					r.lod0Angle99 = Percentile(angles, 0.99);
					r.lod0AngleMean = MeanOf(angles);
				}
				records.push_back(r);
			}
			return records;
		}

		void PrintLevelTable(const char* label, const std::vector<GroupRecord>& records)
		{
			constexpr uint32_t kLevels{ 16 };
			std::printf("[errattr] == %s ==\n", label);
			std::printf("[errattr]  L groups | local/r cum/r | est/local pos/local attr/local nrm/local | attrShare nrmShare(at max)"
				" | prev o->i i->o P99/r maxd/r | lod0 o->i i->o P99/r maxd/r | local/prevSym99 local/prevMax cum/lod0Sym99 cum/lod0Max pos/prevSym99"
				" | angle prev P99 mean / lod0 P99 mean (deg) | regionTris/group\n");
			for (uint32_t L = 1; L < kLevels; ++L)
			{
				std::vector<double> local, cum, est, pos, attr, nrm, attrShare, nrmShare, po, pi, pm, lo, li, lm, rLocalPrev, rLocalPrevMax, rCumL0, rCumL0Max,
					rPosPrev, aP99, aPMean, aL99, aLMean, regionTris;
				for (const GroupRecord& r : records)
				{
					if (std::min(r.level, kLevels - 1) != L || r.radius <= 0.0)
					{
						continue;
					}
					const double inv{ 1.0 / r.radius };
					local.push_back(r.local * inv);
					cum.push_back(r.cumulative * inv);
					if (r.local > 0.0)
					{
						est.push_back(r.split.estimate / r.local);
						pos.push_back(r.split.position / r.local);
						attr.push_back(r.split.attributes / r.local);
						nrm.push_back(r.split.normals / r.local);
					}
					attrShare.push_back(r.split.attributeShare);
					nrmShare.push_back(r.split.normalShare);
					po.push_back(r.prevOutToIn99 * inv);
					pi.push_back(r.prevInToOut99 * inv);
					pm.push_back(r.prevMax * inv);
					lo.push_back(r.lod0OutToIn99 * inv);
					li.push_back(r.lod0InToOut99 * inv);
					lm.push_back(r.lod0Max * inv);
					const double prevSym{ std::max(r.prevOutToIn99, r.prevInToOut99) };
					const double lod0Sym{ std::max(r.lod0OutToIn99, r.lod0InToOut99) };
					if (prevSym > 0.0)
					{
						rLocalPrev.push_back(r.local / prevSym);
						rPosPrev.push_back(r.split.position / prevSym);
					}
					if (r.prevMax > 0.0)
					{
						rLocalPrevMax.push_back(r.local / r.prevMax);
					}
					if (lod0Sym > 0.0)
					{
						rCumL0.push_back(r.cumulative / lod0Sym);
					}
					if (r.lod0Max > 0.0)
					{
						rCumL0Max.push_back(r.cumulative / r.lod0Max);
					}
					aP99.push_back(r.prevAngle99);
					aPMean.push_back(r.prevAngleMean);
					aL99.push_back(r.lod0Angle99);
					aLMean.push_back(r.lod0AngleMean);
					regionTris.push_back(r.regionTriangles);
				}
				if (local.empty())
				{
					continue;
				}
				const auto med = [](const std::vector<double>& v) { return Percentile(v, 0.5); };
				std::printf("[errattr] %2u %6zu | %.4g %.4g | %.2f %.2f %.2f %.2f | %.2f %.2f | %.4g %.4g %.4g | %.4g %.4g %.4g"
					" | %.2f(%.2f-%.2f) %.2f %.2f(%.2f-%.2f) %.2f %.2f | %.1f %.1f / %.1f %.1f | %.0f\n",
					L, local.size(), med(local), med(cum), med(est), med(pos), med(attr), med(nrm), med(attrShare), med(nrmShare),
					med(po), med(pi), med(pm), med(lo), med(li), med(lm),
					med(rLocalPrev), Percentile(rLocalPrev, 0.1), Percentile(rLocalPrev, 0.9), med(rLocalPrevMax),
					med(rCumL0), Percentile(rCumL0, 0.1), Percentile(rCumL0, 0.9), med(rCumL0Max), med(rPosPrev),
					med(aP99), med(aPMean), med(aL99), med(aLMean), med(regionTris));
			}
		}

		void RunLocalVsCumulative(const size_t meshCount, const uint64_t maxLod0Triangles, const char* onlyHex)
		{
			const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
			if (cookedDir.empty())
			{
				GTEST_SKIP() << "Cooked ディレクトリなし";
			}
			const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
			std::vector<GroupRecord> all{};
			size_t done{ 0 };
			for (const CookedEntry& e : catalog.entries)
			{
				if (done >= meshCount)
				{
					break;
				}
				if (e.foliage || e.lod0Triangles > maxLod0Triangles || (onlyHex != nullptr && e.hex.rfind(onlyHex, 0) != 0))
				{
					continue;
				}
				const auto source{ catalog.sourceOf.find(e.hex) };
				if (source == catalog.sourceOf.end())
				{
					continue;
				}
				RenderMeshData mesh{};
				if (!RecookFromSource(source->second, false, mesh, nullptr))
				{
					continue;
				}
				++done;
				std::printf("[errattr] mesh %s (%s) LOD0 %llu tris groups %zu\n", e.hex.c_str(), source->second.filename().string().c_str(), e.lod0Triangles,
					mesh.dagGroups.size());
				std::fflush(stdout);
				const std::vector<GroupRecord> records{ AuditMesh(mesh) };
				PrintLevelTable(e.hex.c_str(), records);
				all.insert(all.end(), records.begin(), records.end());
				std::fflush(stdout);
			}
			PrintLevelTable("all", all);
		}
	}

	TEST(MeshletErrorAttribution, DISABLED_LocalVsCumulativeOne)
	{
		error_attribution::RunLocalVsCumulative(1, 200000, nullptr);
	}

	TEST(MeshletErrorAttribution, DISABLED_LocalVsCumulativeTop10)
	{
		error_attribution::RunLocalVsCumulative(10, 200000, nullptr);
	}

	// §47(MeshletCookQuality.md): Saved/MeshletLodFit/guids.txt の資産ごとに、グループごとの返り値の形 / 属性の項の推定(§17.1 の EstimateErrorSplit)を
	// Saved/MeshletLodFit/<hex>.split.csv に書く(鍵 = cx,cy,cz,radius,groupError = feat.csv と同じ。属性の割合 = 2 乗の比)。計測用(合否なし)。
	TEST(MeshletErrorAttribution, DISABLED_LocalVsCumulativeSplitCsv)
	{
		using namespace error_attribution;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path dir{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletLodFit" };
		std::ifstream list{ dir / "guids.txt" };
		ASSERT_TRUE(list.good()) << (dir / "guids.txt").string();
		const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
		std::string hex{};
		while (std::getline(list, hex))
		{
			while (!hex.empty() && (hex.back() == '\r' || hex.back() == ' '))
			{
				hex.pop_back();
			}
			if (hex.empty())
			{
				continue;
			}
			const auto source{ catalog.sourceOf.find(hex) };
			if (source == catalog.sourceOf.end())
			{
				ADD_FAILURE() << "元の資産が無い " << hex;
				continue;
			}
			RenderMeshData mesh{};
			ASSERT_TRUE(RecookFromSource(source->second, false, mesh, nullptr)) << hex;
			const std::vector<GroupRecord> records{ AuditMesh(mesh) };
			std::ofstream csv{ dir / (hex + ".split.csv") };
			csv << std::setprecision(9);
			csv << "level,cx,cy,cz,radius,groupError,local,estimate,position,attributes,normals,attributeShare,normalShare,prevInToOut99,prevOutToIn99\n";
			for (const GroupRecord& r : records)
			{
				csv << r.level << ',' << static_cast<float>(r.center[0]) << ',' << static_cast<float>(r.center[1]) << ',' << static_cast<float>(r.center[2]) << ','
					<< static_cast<float>(r.radius) << ',' << static_cast<float>(r.cumulative) << ',' << r.local << ',' << r.split.estimate << ',' << r.split.position << ','
					<< r.split.attributes << ',' << r.split.normals << ',' << r.split.attributeShare << ',' << r.split.normalShare << ',' << r.prevInToOut99 << ','
					<< r.prevOutToIn99 << '\n';
			}
			std::printf("[a47split] %s groups %zu -> %s\n", hex.c_str(), records.size(), (dir / (hex + ".split.csv")).string().c_str());
			std::fflush(stdout);
		}
	}

	// 実行時の可視リストの書き出し(stats.Meshlet.DumpVisible = Samples/Sandbox/Saved/MeshletVisibleDump.txt)を資産へ対応づけて
	// Samples/Sandbox/Saved/MeshletVisibleByAsset.csv(資産ごと)と MeshletVisibleByInstance.csv(インスタンスごと)へ書く。
	// 任意の依頼 Samples/Sandbox/Saved/MeshletVisibleDumpRequest.txt の `cooked <フォルダ>` = 対応づけに使う cooked(c01 を --cooked-dir の
	// 置き場で撮ったとき。既定 = Samples/Sandbox の Cooked)。
	TEST(MeshletErrorAttribution, DISABLED_VisibleDumpByAsset)
	{
		using namespace error_attribution;
		const std::filesystem::path sandboxCookedDir{ FindSandboxCookedDir() };
		if (sandboxCookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ sandboxCookedDir.parent_path().parent_path() / "Saved" };
		std::filesystem::path cookedDir{ sandboxCookedDir };
		if (std::ifstream request{ savedDir / "MeshletVisibleDumpRequest.txt" }; request)
		{
			std::string requestLine{};
			while (std::getline(request, requestLine))
			{
				std::istringstream fields{ requestLine };
				std::string kind{};
				if (fields >> kind && kind == "cooked")
				{
					std::string rest{};
					std::getline(fields >> std::ws, rest);
					cookedDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
				}
			}
		}
		const std::filesystem::path dumpPath{ savedDir / "MeshletVisibleDump.txt" };
		std::ifstream dump{ dumpPath };
		if (!dump)
		{
			GTEST_SKIP() << "可視リストの書き出しが無い: " << dumpPath.string();
		}
		struct MeshRecord final
		{
			uint32_t clusters{ 0 };
			bool paged{ false };
			uint32_t submeshes{ 0 };
			float lo[3]{}, hi[3]{};
			int64_t entry{ -1 }; // catalog の番号
		};
		struct Instance final
		{
			uint32_t meshIndex{ 0 };
			float model[16]{};
		};
		std::map<uint32_t, MeshRecord> meshes{};
		std::unordered_map<uint32_t, Instance> instances{};
		std::vector<std::array<uint32_t, 3>> visible{}; // {phase, instance, meshlet}
		std::string line{};
		while (std::getline(dump, line))
		{
			std::istringstream in{ line };
			std::string tag{};
			in >> tag;
			if (tag == "M")
			{
				uint32_t index{ 0 }, paged{ 0 };
				MeshRecord m{};
				in >> index >> m.clusters >> paged >> m.submeshes >> m.lo[0] >> m.lo[1] >> m.lo[2] >> m.hi[0] >> m.hi[1] >> m.hi[2];
				m.paged = paged != 0;
				meshes[index] = m;
			}
			else if (tag == "I")
			{
				uint32_t slot{ 0 };
				Instance i{};
				in >> slot >> i.meshIndex;
				for (float& v : i.model)
				{
					in >> v;
				}
				instances[slot] = i;
			}
			else if (tag == "V")
			{
				std::array<uint32_t, 3> v{};
				in >> v[0] >> v[1] >> v[2];
				visible.push_back(v);
			}
		}
		std::printf("[visdump] meshes %zu instances %zu visible %zu\n", meshes.size(), instances.size(), visible.size());
		const CookedCatalog catalog{ CollectCookedCatalog(cookedDir, sandboxCookedDir.parent_path().parent_path() / "Assets") };
		// 指紋(クラスタ数・ページ化・境界)で cook 済みへ対応づける。
		uint32_t matched{ 0 }, ambiguous{ 0 };
		for (auto& [index, m] : meshes)
		{
			double best{ DBL_MAX };
			uint32_t candidates{ 0 };
			for (size_t e = 0; e < catalog.entries.size(); ++e)
			{
				const CookedEntry& c{ catalog.entries[e] };
				if (c.clusters != m.clusters || c.paged != m.paged)
				{
					continue;
				}
				double d{ 0.0 };
				for (uint32_t k = 0; k < 3; ++k)
				{
					d += std::abs(static_cast<double>(c.boundsMin[k]) - m.lo[k]) + std::abs(static_cast<double>(c.boundsMax[k]) - m.hi[k]);
				}
				++candidates;
				if (d < best)
				{
					best = d;
					m.entry = static_cast<int64_t>(e);
				}
			}
			matched += m.entry >= 0 ? 1u : 0u;
			ambiguous += candidates > 1 ? 1u : 0u;
		}
		std::printf("[visdump] matched %u / %zu (candidates > 1: %u)\n", matched, meshes.size(), ambiguous);
		// 資産ごと・インスタンスごとの描画量。
		struct AssetSum final
		{
			uint64_t clusters{ 0 }, triangles{ 0 };
			std::map<uint32_t, uint64_t> instanceTriangles{};
			std::map<uint32_t, uint64_t> instanceClusters{};
			std::map<uint32_t, uint64_t> meshletUse{}; // 描いたクラスタ番号 → 回数
		};
		std::map<int64_t, AssetSum> byAsset{};
		std::map<int64_t, std::vector<uint32_t>> triangleCountOf{}; // 資産 → クラスタごとの三角形数(cook 済みのヘッダ)
		std::map<int64_t, std::vector<float>> lodErrorOf{};
		uint64_t unmatchedTriangles{ 0 }, totalTriangles{ 0 }, totalClusters{ 0 };
		const auto loadHeaders = [&](const int64_t entry)
		{
			if (triangleCountOf.contains(entry))
			{
				return;
			}
			const std::u8string path{ catalog.entries[static_cast<size_t>(entry)].cooked.u8string() };
			LoadedRenderMesh loaded{};
			std::vector<uint32_t>& tris{ triangleCountOf[entry] };
			std::vector<float>& errors{ lodErrorOf[entry] };
			if (!ReadMeshAssetFile(path.c_str(), loaded))
			{
				return;
			}
			if (loaded.view.streaming.paged)
			{
				const MeshStreamingView& sv{ loaded.view.streaming };
				const std::byte* const root{ sv.rootBlock.data() };
				for (uint32_t m = 0; m < sv.clusterCount; ++m)
				{
					StaticMeshMeshlet header{};
					MeshletCullInfo cull{};
					std::memcpy(&header, root + sv.root.meshletViewOffset + static_cast<uint64_t>(m) * sizeof(header), sizeof(header));
					std::memcpy(&cull, root + sv.root.cullInfoOffset + static_cast<uint64_t>(m) * sizeof(cull), sizeof(cull));
					tris.push_back(TriangleCountOf(header));
					errors.push_back(cull.lodError);
				}
			}
			else
			{
				for (size_t m = 0; m < loaded.view.meshlets.size(); ++m)
				{
					tris.push_back(TriangleCountOf(loaded.view.meshlets[m]));
					errors.push_back(m < loaded.view.meshletCullInfo.size() ? loaded.view.meshletCullInfo[m].lodError : 0.0f);
				}
			}
		};
		for (const auto& [phase, slot, meshlet] : visible)
		{
			const auto instance{ instances.find(slot) };
			if (instance == instances.end())
			{
				continue;
			}
			const auto mesh{ meshes.find(instance->second.meshIndex) };
			const int64_t entry{ mesh != meshes.end() ? mesh->second.entry : -1 };
			uint32_t triangles{ 0 };
			if (entry >= 0)
			{
				loadHeaders(entry);
				const std::vector<uint32_t>& tris{ triangleCountOf[entry] };
				triangles = meshlet < tris.size() ? tris[meshlet] : 0u;
			}
			AssetSum& sum{ byAsset[entry] };
			++sum.clusters;
			sum.triangles += triangles;
			sum.instanceTriangles[slot] += triangles;
			++sum.instanceClusters[slot];
			++sum.meshletUse[meshlet];
			totalTriangles += triangles;
			++totalClusters;
			unmatchedTriangles += entry < 0 ? triangles : 0u;
		}
		std::printf("[visdump] total clusters %llu triangles %llu (unmatched assets: clusters %llu)\n", totalClusters, totalTriangles,
			byAsset.contains(-1) ? byAsset[-1].clusters : 0ull);
		std::vector<std::pair<int64_t, uint64_t>> order{};
		for (const auto& [entry, sum] : byAsset)
		{
			if (entry >= 0)
			{
				order.emplace_back(entry, sum.triangles);
			}
		}
		std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		// 資産の詳細(上位 kDetailed): cook し直して、描いたクラスタの段・充填・細長い三角形・材質・境界の固定を出す。
		constexpr size_t kDetailed{ 30 };
		std::ofstream assetCsv{ savedDir / "MeshletVisibleByAsset.csv" };
		assetCsv << "rank,guid,name,paged,foliage,lod0Tris,clustersTotal,submeshes,materials,drawnClusters,drawnTris,fill,instancesDrawn,levels,"
			"drawnLevelHist,sliverLod0,sliverDrawn,lockSubmeshPct,lockGroupPct,seamPct,levelMatchPct\n";
		for (size_t rank = 0; rank < order.size(); ++rank)
		{
			const int64_t entry{ order[rank].first };
			const CookedEntry& c{ catalog.entries[static_cast<size_t>(entry)] };
			const AssetSum& sum{ byAsset[entry] };
			const auto source{ catalog.sourceOf.find(c.hex) };
			const std::string name{ source != catalog.sourceOf.end() ? source->second.stem().string() : std::string{ "?" } };
			std::string levelHist{}, sliverLod0{}, sliverDrawn{}, lockSub{}, lockGroup{}, seam{}, levelMatch{};
			uint32_t submeshes{ 0 }, materials{ 0 }, levels{ 0 };
			if (rank < kDetailed && source != catalog.sourceOf.end())
			{
				RenderMeshData mesh{};
				MeshletBuildDiagnostics diagnostics{};
				if (RecookFromSource(source->second, c.foliage, mesh, &diagnostics))
				{
					submeshes = static_cast<uint32_t>(mesh.subMeshes.size());
					std::vector<uint32_t> slots{};
					for (const StaticMeshSubMesh& s : mesh.subMeshes)
					{
						slots.push_back(s.materialSlot);
					}
					std::sort(slots.begin(), slots.end());
					materials = static_cast<uint32_t>(std::unique(slots.begin(), slots.end()) - slots.begin());
					levels = diagnostics.dagLevels;
					// クラスタの段(LOD0 = 0、グループ g の発行 = g.level + 1)と、誤差 → 段(ページ化は番号が振り直されるので誤差の値で引く)。
					std::vector<uint32_t> levelOf(mesh.meshlets.size(), 0);
					std::map<float, uint32_t> levelOfError{};
					for (const MeshletDagGroup& g : mesh.dagGroups)
					{
						for (const uint32_t m : g.generated)
						{
							levelOf[m] = g.level + 1;
						}
						levelOfError[g.error] = g.level + 1;
					}
					levelOfError[0.0f] = 0;
					// 細長い三角形(高さ / 最長辺 < 0.1)の割合を段ごとに。
					std::vector<uint64_t> trisOfLevel(32, 0), sliversOfLevel(32, 0);
					for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
					{
						std::vector<uint32_t> idx{};
						AppendClusterTriangles(mesh, m, idx);
						const uint32_t L{ std::min<uint32_t>(levelOf[m], 31) };
						for (size_t t = 0; t + 2 < idx.size(); t += 3)
						{
							const V3 a{ PositionOf(mesh, idx[t]) }, b{ PositionOf(mesh, idx[t + 1]) }, cc{ PositionOf(mesh, idx[t + 2]) };
							const double longest{ std::max({ Length(Sub(b, a)), Length(Sub(cc, b)), Length(Sub(a, cc)) }) };
							const double height{ longest > 0.0 ? Length(Cross(Sub(b, a), Sub(cc, a))) / longest : 0.0 };
							++trisOfLevel[L];
							sliversOfLevel[L] += (longest <= 0.0 || height / longest < 0.1) ? 1u : 0u;
						}
					}
					// 描いたクラスタの段の分布(誤差で引く)。
					const std::vector<float>& errors{ lodErrorOf[entry] };
					std::vector<uint64_t> drawnOfLevel(33, 0); // [32] = 引けない
					for (const auto& [meshlet, count] : sum.meshletUse)
					{
						uint32_t L{ 32 };
						if (meshlet < errors.size())
						{
							const auto it{ levelOfError.find(errors[meshlet]) };
							if (it != levelOfError.end())
							{
								L = std::min<uint32_t>(it->second, 31);
							}
						}
						drawnOfLevel[L] += count;
					}
					uint64_t drawnSliverWeighted{ 0 }, drawnWeighted{ 0 };
					for (uint32_t L = 0; L < 32; ++L)
					{
						if (drawnOfLevel[L] > 0)
						{
							levelHist += "L" + std::to_string(L) + ":" + std::to_string(drawnOfLevel[L]) + " ";
							if (trisOfLevel[L] > 0)
							{
								drawnSliverWeighted += drawnOfLevel[L] * sliversOfLevel[L] * 1000 / trisOfLevel[L];
								drawnWeighted += drawnOfLevel[L];
							}
						}
					}
					if (drawnOfLevel[32] > 0)
					{
						levelHist += "?:" + std::to_string(drawnOfLevel[32]);
					}
					char buf[64];
					std::snprintf(buf, sizeof(buf), "%.3f", trisOfLevel[0] > 0 ? static_cast<double>(sliversOfLevel[0]) / static_cast<double>(trisOfLevel[0]) : 0.0);
					sliverLod0 = buf;
					std::snprintf(buf, sizeof(buf), "%.3f", drawnWeighted > 0 ? static_cast<double>(drawnSliverWeighted) / 1000.0 / static_cast<double>(drawnWeighted) : 0.0);
					sliverDrawn = buf;
					uint64_t unique{ 0 }, sub{ 0 }, grp{ 0 }, seamCount{ 0 };
					for (size_t L = 1; L < diagnostics.levels.size(); ++L)
					{
						unique += diagnostics.levels[L].uniquePositions;
						sub += diagnostics.levels[L].lockedSubmeshBorder;
						grp += diagnostics.levels[L].lockedGroupBorder;
						seamCount += diagnostics.levels[L].seamPositions;
					}
					const auto pct = [&](const uint64_t a) { std::snprintf(buf, sizeof(buf), "%.1f", unique > 0 ? 100.0 * static_cast<double>(a) / static_cast<double>(unique) : 0.0); return std::string{ buf }; };
					lockSub = pct(sub);
					lockGroup = pct(grp);
					seam = pct(seamCount);
					std::snprintf(buf, sizeof(buf), "%.1f", sum.clusters > 0 ? 100.0 * static_cast<double>(sum.clusters - drawnOfLevel[32]) / static_cast<double>(sum.clusters) : 0.0);
					levelMatch = buf;
				}
			}
			char line2[256];
			std::snprintf(line2, sizeof(line2), "%.3f", sum.clusters > 0 ? static_cast<double>(sum.triangles) / (128.0 * static_cast<double>(sum.clusters)) : 0.0);
			assetCsv << rank << "," << c.hex << "," << name << "," << (c.paged ? 1 : 0) << "," << (c.foliage ? 1 : 0) << "," << c.lod0Triangles << ","
				<< c.clusters << "," << submeshes << "," << materials << "," << sum.clusters << "," << sum.triangles << "," << line2 << ","
				<< sum.instanceTriangles.size() << "," << levels << "," << levelHist << "," << sliverLod0 << "," << sliverDrawn << "," << lockSub << ","
				<< lockGroup << "," << seam << "," << levelMatch << "\n";
			if (rank < kDetailed)
			{
				std::printf("[visdump] #%zu %s %s tris %llu clusters %llu fill %s levels %s\n", rank, c.hex.c_str(), name.c_str(), sum.triangles, sum.clusters,
					line2, levelHist.c_str());
				std::fflush(stdout);
			}
		}
		// インスタンスごと(世界の境界の中心と半径 = model × 局所の境界)。
		std::ofstream instanceCsv{ savedDir / "MeshletVisibleByInstance.csv" };
		// m0..m15 = インスタンスのモデル行列(列メジャー。代理の物差しが c01 の視点を資産の空間へ戻すのに使う。MeshletCookQuality.md §60)。
		instanceCsv << std::setprecision(9) << "guid,slot,drawnClusters,drawnTris,cx,cy,cz,radius,maxScale";
		for (uint32_t k = 0; k < 16; ++k)
		{
			instanceCsv << ",m" << k;
		}
		instanceCsv << "\n";
		for (const auto& [entry, sum] : byAsset)
		{
			if (entry < 0)
			{
				continue;
			}
			const CookedEntry& c{ catalog.entries[static_cast<size_t>(entry)] };
			for (const auto& [slot, tris] : sum.instanceTriangles)
			{
				const Instance& inst{ instances[slot] };
				const float* const m{ inst.model };
				const double lc[3]{ 0.5 * (c.boundsMin[0] + c.boundsMax[0]), 0.5 * (c.boundsMin[1] + c.boundsMax[1]), 0.5 * (c.boundsMin[2] + c.boundsMax[2]) };
				// 列メジャー: 列 k = m[4k..4k+3]。
				const double wc[3]{ m[0] * lc[0] + m[4] * lc[1] + m[8] * lc[2] + m[12], m[1] * lc[0] + m[5] * lc[1] + m[9] * lc[2] + m[13],
					m[2] * lc[0] + m[6] * lc[1] + m[10] * lc[2] + m[14] };
				double maxScale{ 0.0 };
				for (uint32_t k = 0; k < 3; ++k)
				{
					maxScale = std::max(maxScale, std::sqrt(static_cast<double>(m[4 * k]) * m[4 * k] + static_cast<double>(m[4 * k + 1]) * m[4 * k + 1]
						+ static_cast<double>(m[4 * k + 2]) * m[4 * k + 2]));
				}
				const double dx{ c.boundsMax[0] - c.boundsMin[0] }, dy{ c.boundsMax[1] - c.boundsMin[1] }, dz{ c.boundsMax[2] - c.boundsMin[2] };
				const double radius{ 0.5 * std::sqrt(dx * dx + dy * dy + dz * dz) * maxScale };
				instanceCsv << c.hex << "," << slot << "," << sum.instanceClusters.at(slot) << "," << tris << "," << wc[0] << "," << wc[1] << "," << wc[2] << ","
					<< radius << "," << maxScale;
				for (uint32_t k = 0; k < 16; ++k)
				{
					instanceCsv << "," << m[k];
				}
				instanceCsv << "\n";
			}
		}
		std::printf("[visdump] wrote %s and MeshletVisibleByInstance.csv\n", (savedDir / "MeshletVisibleByAsset.csv").string().c_str());
	}
}

namespace zen::test
{
	// 資産 1 つの切り口(主ビュー 1080p・縦の視野 58.7155°・カリングなし)を距離ごとに数える(§17.3 の UE との比較の Zen 側)。
	// 入力 Samples/Sandbox/Saved/MeshletCutRequest.txt: 行 = "<guid> <D1> <D2> ..."(D = 局所の単位でのカメラと境界の中心の距離。
	// カメラは中心から -X 方向 = UE の -X)。出力 MeshletCutResult.txt: 行 = "<guid> <D> <T> <clusters> <tris>"。
	TEST(MeshletErrorAttribution, DISABLED_CutAtDistances)
	{
		using namespace error_attribution;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletCutRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletCutRequest.txt が無い";
		}
		std::map<std::string, std::filesystem::path> cookedOf{};
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ cookedDir })
		{
			if (entry.path().extension() == L".znasset")
			{
				cookedOf[GuidHexOf(entry.path())] = entry.path();
			}
		}
		std::ofstream result{ savedDir / "MeshletCutResult.txt" };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream in{ line };
			std::string guid{};
			in >> guid;
			std::vector<double> distances{};
			double d{ 0.0 };
			while (in >> d)
			{
				distances.push_back(d);
			}
			const auto it{ cookedOf.find(guid) };
			if (it == cookedOf.end())
			{
				std::printf("[cut] %s: cook 済みが無い\n", guid.c_str());
				continue;
			}
			const std::u8string path{ it->second.u8string() };
			LoadedRenderMesh loaded{};
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), loaded));
			std::vector<std::pair<uint32_t, MeshletCullInfo>> clusters{};
			if (loaded.view.streaming.paged)
			{
				const MeshStreamingView& sv{ loaded.view.streaming };
				const std::byte* const root{ sv.rootBlock.data() };
				for (uint32_t m = 0; m < sv.clusterCount; ++m)
				{
					StaticMeshMeshlet header{};
					MeshletCullInfo cull{};
					std::memcpy(&header, root + sv.root.meshletViewOffset + static_cast<uint64_t>(m) * sizeof(header), sizeof(header));
					std::memcpy(&cull, root + sv.root.cullInfoOffset + static_cast<uint64_t>(m) * sizeof(cull), sizeof(cull));
					clusters.emplace_back(TriangleCountOf(header), cull);
				}
			}
			else
			{
				for (size_t m = 0; m < loaded.view.meshlets.size() && m < loaded.view.meshletCullInfo.size(); ++m)
				{
					clusters.emplace_back(TriangleCountOf(loaded.view.meshlets[m]), loaded.view.meshletCullInfo[m]);
				}
			}
			const double center[3]{ 0.5 * (loaded.view.boundsMin.GetX() + loaded.view.boundsMax.GetX()),
				0.5 * (loaded.view.boundsMin.GetY() + loaded.view.boundsMax.GetY()), 0.5 * (loaded.view.boundsMin.GetZ() + loaded.view.boundsMax.GetZ()) };
			for (const double distance : distances)
			{
				const double camera[3]{ center[0] - distance, center[1], center[2] };
				const auto project = [&](const float* c, const float radius, const float error)
				{
					const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
					const double dist{ std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3) };
					return error * lodScale / dist;
				};
				for (const double threshold : { 0.8, 1.0 })
				{
					uint64_t chosenClusters{ 0 }, chosenTriangles{ 0 };
					for (const auto& [triangles, cull] : clusters)
					{
						const bool root{ cull.parentError > 1.0e30f };
						const double self{ project(cull.lodCenter, cull.lodRadius, cull.lodError) };
						const double parent{ root ? 0.0 : project(cull.parentCenter, cull.parentRadius, cull.parentError) };
						if (self <= threshold && (root || parent > threshold))
						{
							++chosenClusters;
							chosenTriangles += triangles;
						}
					}
					result << guid << " " << distance << " " << threshold << " " << chosenClusters << " " << chosenTriangles << "\n";
				}
			}
		}
		std::printf("[cut] wrote %s\n", (savedDir / "MeshletCutResult.txt").string().c_str());
	}
}

namespace zen::test
{
	namespace error_attribution
	{
		// 再 cook したメッシュの切り口(カリングなし。カメラは境界の中心から -X 方向に distance)。
		[[nodiscard]] std::pair<uint64_t, uint64_t> CutOf(const RenderMeshData& mesh, const double distance, const double threshold)
		{
			const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
			const double camera[3]{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) - distance, 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const auto project = [&](const float* c, const float radius, const float error)
			{
				const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
				return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
			};
			uint64_t clusters{ 0 }, triangles{ 0 };
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
				const bool root{ cull.parentError > 1.0e30f };
				if (project(cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold
					&& (root || project(cull.parentCenter, cull.parentRadius, cull.parentError) > threshold))
				{
					++clusters;
					triangles += TriangleCountOf(mesh.meshlets[m]);
				}
			}
			return { clusters, triangles };
		}

		void PrintLevelDiagnostics(const char* label, const MeshletBuildDiagnostics& d)
		{
			std::printf("[diag] %s levels %u\n", label, d.dagLevels);
			std::printf("[diag]   L | inCl groups prog stall | tris in -> target -> simp -> final (simp/in%%) | lock sub%% grp%% seam%% | stepErr simp/sloppy/edge/prune avg max groupMax"
				" | emitted cl tris tri/cl partial%%\n");
			for (size_t L = 0; L < d.levels.size(); ++L)
			{
				const MeshletBuildLevelDiagnostics& a{ d.levels[L] };
				const double pos{ a.uniquePositions > 0 ? 100.0 / static_cast<double>(a.uniquePositions) : 0.0 };
				std::printf("[diag]  %2zu | %5llu %5llu %5llu %4llu | %7llu -> %7llu -> %7llu -> %7llu (%5.1f%%) | %4.1f %4.1f %4.1f | %llu/%llu/%llu/%llu %.4g %.4g %.4g"
					" | %5llu %7llu %5.1f %4.1f\n",
					L, a.inputClusters, a.groups, a.groupsProgressed, a.groupsCarriedNoProgress, a.inputTriangles, a.targetTriangles, a.simplifiedTriangles,
					a.finalTriangles, a.inputTriangles > 0 ? 100.0 * static_cast<double>(a.simplifiedTriangles) / static_cast<double>(a.inputTriangles) : 0.0,
					static_cast<double>(a.lockedSubmeshBorder) * pos, static_cast<double>(a.lockedGroupBorder) * pos, static_cast<double>(a.seamPositions) * pos,
					a.stepErrorFromSimplify, a.stepErrorFromSloppy, a.stepErrorEdgeCapped, a.stepErrorFromPrune,
					a.groupsProgressed > 0 ? a.stepErrorSum / static_cast<double>(a.groupsProgressed) : 0.0, static_cast<double>(a.stepErrorMax),
					static_cast<double>(a.groupErrorMax), a.clusters, a.emittedTriangles,
					a.clusters > 0 ? static_cast<double>(a.emittedTriangles) / static_cast<double>(a.clusters) : 0.0,
					a.clusters > 0 ? 100.0 * static_cast<double>(a.clustersPartial) / static_cast<double>(a.clusters) : 0.0);
			}
		}

		// 連結成分(位置で溶接)の数と大きさ、サブメッシュごとの三角形数。
		void PrintComponents(const RenderMeshData& mesh)
		{
			const std::vector<uint32_t> positionOf{ BuildPositionRepresentatives(mesh) };
			std::vector<uint32_t> parent(mesh.vertices.size());
			for (uint32_t v = 0; v < parent.size(); ++v)
			{
				parent[v] = v;
			}
			const auto find = [&](uint32_t x)
			{
				while (parent[x] != x)
				{
					parent[x] = parent[parent[x]];
					x = parent[x];
				}
				return x;
			};
			for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
			{
				const uint32_t a{ find(positionOf[mesh.indices[i]]) };
				for (uint32_t k = 1; k < 3; ++k)
				{
					const uint32_t b{ find(positionOf[mesh.indices[i + k]]) };
					if (a != b)
					{
						parent[b] = a;
					}
				}
			}
			std::map<uint32_t, uint64_t> sizes{};
			for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
			{
				++sizes[find(positionOf[mesh.indices[i]])];
			}
			std::vector<uint64_t> s{};
			for (const auto& [root, count] : sizes)
			{
				s.push_back(count);
			}
			std::sort(s.begin(), s.end());
			uint64_t smallComponents{ 0 }, smallTris{ 0 };
			for (const uint64_t c : s)
			{
				smallComponents += c < 128 ? 1u : 0u;
				smallTris += c < 128 ? c : 0u;
			}
			std::printf("[diag] components %zu (median %llu tris, max %llu, <128 tris: %llu comps / %llu tris) submeshes:", s.size(), s.empty() ? 0ull : s[s.size() / 2],
				s.empty() ? 0ull : s.back(), smallComponents, smallTris);
			for (const StaticMeshSubMesh& sm : mesh.subMeshes)
			{
				std::printf(" %u", sm.indexCount / 3);
			}
			std::printf("\n");
		}

		struct DiagVariant final
		{
			const char* name;
			float normal;
			float uv0;
		};

		void DiagnoseAsset(const char* hexPrefix, const std::vector<double>& distances, const bool audit)
		{
			const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
			if (cookedDir.empty())
			{
				GTEST_SKIP() << "Cooked ディレクトリなし";
			}
			const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
			for (const CookedEntry& e : catalog.entries)
			{
				if (e.hex.rfind(hexPrefix, 0) != 0)
				{
					continue;
				}
				const auto source{ catalog.sourceOf.find(e.hex) };
				ASSERT_NE(source, catalog.sourceOf.end());
				std::printf("[diag] === %s %s LOD0 %llu paged %d foliage %d ===\n", e.hex.c_str(), source->second.stem().string().c_str(), e.lod0Triangles,
					e.paged ? 1 : 0, e.foliage ? 1 : 0);
				const DiagVariant variants[]{ { "default", 0.5f, 0.25f }, { "uv0", 0.5f, 0.0f }, { "n0", 0.0f, 0.25f }, { "n0uv0", 0.0f, 0.0f },
					{ "n0.1", 0.1f, 0.25f } };
				for (const DiagVariant& v : variants)
				{
					RenderMeshData mesh{};
					const std::u8string sourcePath{ source->second.u8string() };
					ASSERT_TRUE(ReadImportedMeshGeometryFromAsset(sourcePath.c_str(), mesh));
					if (&v == &variants[0])
					{
						PrintComponents(mesh);
					}
					MeshletBuildDiagnostics diagnostics{};
					MeshletBuildOptions options{};
					options.aggregateGeometry = e.foliage;
					options.normalAttributeWeight = v.normal;
					options.uv0AttributeWeight = v.uv0;
					options.diagnostics = &diagnostics;
					BuildMeshlets(mesh, options);
					std::printf("[diag] variant %s: clusters %zu\n", v.name, mesh.meshlets.size());
					PrintLevelDiagnostics(v.name, diagnostics);
					for (const double d : distances)
					{
						const auto [c08, t08] = CutOf(mesh, d, 0.8);
						const auto [c10, t10] = CutOf(mesh, d, 1.0);
						std::printf("[diag] variant %s D %.1f: T0.8 clusters %llu tris %llu | T1 clusters %llu tris %llu\n", v.name, d, c08, t08, c10, t10);
					}
					if (audit && &v == &variants[0])
					{
						const std::vector<GroupRecord> records{ AuditMesh(mesh) };
						PrintLevelTable(e.hex.c_str(), records);
					}
					std::fflush(stdout);
				}
				return;
			}
			std::printf("[diag] %s: 見つからない\n", hexPrefix);
		}
	}

	TEST(MeshletErrorAttribution, DISABLED_DiagnoseProxy0202)
	{
		error_attribution::DiagnoseAsset("36b9ae09", { 16.0, 30.0, 73.0, 150.0, 254.0 }, true);
	}

	TEST(MeshletErrorAttribution, DISABLED_DiagnoseFlowerPots)
	{
		error_attribution::DiagnoseAsset("2598ef50", { 16.0, 30.0 }, false);
		error_attribution::DiagnoseAsset("180b7f4c", { 10.2, 39.0 }, false);
	}
}

namespace zen::test
{
	namespace error_attribution
	{
		// 切り口(カリングなし)の三角形を集める。
		void CutTriangles(const RenderMeshData& mesh, const double distance, const double threshold, std::vector<uint32_t>& out, uint64_t& clusters)
		{
			const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
			const double camera[3]{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) - distance, 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const auto project = [&](const float* c, const float radius, const float error)
			{
				const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
				return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
			};
			clusters = 0;
			for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
				const bool root{ cull.parentError > 1.0e30f };
				if (project(cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold
					&& (root || project(cull.parentCenter, cull.parentRadius, cull.parentError) > threshold))
				{
					++clusters;
					AppendClusterTriangles(mesh, m, out);
				}
			}
		}

		struct LodVariant final
		{
			const char* name;
			MeshletLodErrorSource source;
			float factor;
			float normal;
			bool clamped{ false };
		};

		void CompareLodErrorVariants(const char* hexPrefix, const std::vector<double>& distances)
		{
			const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
			if (cookedDir.empty())
			{
				GTEST_SKIP() << "Cooked ディレクトリなし";
			}
			const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
			const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
			for (const CookedEntry& e : catalog.entries)
			{
				if (e.hex.rfind(hexPrefix, 0) != 0)
				{
					continue;
				}
				const auto source{ catalog.sourceOf.find(e.hex) };
				ASSERT_NE(source, catalog.sourceOf.end());
				std::printf("[lodvar] === %s %s LOD0 %llu ===\n", e.hex.c_str(), source->second.stem().string().c_str(), e.lod0Triangles);
				const LodVariant variants[]{ { "V3", MeshletLodErrorSource::Simplify, 2.0f, 0.5f }, { "cap1", MeshletLodErrorSource::ShapeCapped, 1.0f, 0.5f },
					{ "cap2", MeshletLodErrorSource::ShapeCapped, 2.0f, 0.5f }, { "cap4", MeshletLodErrorSource::ShapeCapped, 4.0f, 0.5f },
					{ "shape", MeshletLodErrorSource::SampledShape, 1.0f, 0.5f }, { "n0", MeshletLodErrorSource::Simplify, 2.0f, 0.0f }, { "clamp", MeshletLodErrorSource::Simplify, 2.0f, 0.5f, true } };
				for (const LodVariant& v : variants)
				{
					RenderMeshData mesh{};
					const std::u8string sourcePath{ source->second.u8string() };
					ASSERT_TRUE(ReadImportedMeshGeometryFromAsset(sourcePath.c_str(), mesh));
					MeshletBuildOptions options{};
					options.aggregateGeometry = e.foliage;
					options.lodErrorSource = v.source;
					options.lodErrorShapeCapFactor = v.factor;
					options.normalAttributeWeight = v.normal;
					options.simplifyErrorClamped = v.clamped;
					MeshletBuildDiagnostics diagnostics{};
					options.diagnostics = &diagnostics;
					BuildMeshlets(mesh, options);
					std::printf("[lodvar] %-5s stepErr avg by level:", v.name);
					for (size_t L = 1; L < diagnostics.levels.size(); ++L)
					{
						const MeshletBuildLevelDiagnostics& a{ diagnostics.levels[L] };
						std::printf(" %.3g", a.groupsProgressed > 0 ? a.stepErrorSum / static_cast<double>(a.groupsProgressed) : 0.0);
					}
					std::printf("\n");
					std::vector<uint32_t> lod0{};
					const uint32_t lod0Count{ mesh.meshletLods.front().meshletCount };
					for (uint32_t m = 0; m < lod0Count; ++m)
					{
						AppendClusterTriangles(mesh, m, lod0);
					}
					const TriangleGrid lod0Grid{ mesh, lod0 };
					for (const double d : distances)
					{
						for (const double t : { 0.8, 1.0 })
						{
							std::vector<uint32_t> cut{};
							uint64_t clusters{ 0 };
							CutTriangles(mesh, d, t, cut, clusters);
							const TriangleGrid cutGrid{ mesh, cut };
							DirectedStats a{}, b{};
							MeasureDirected(mesh, cut, lod0Grid, 20000, a);
							MeasureDirected(mesh, lod0, cutGrid, 20000, b);
							std::vector<double> angles{ a.anglesDeg };
							angles.insert(angles.end(), b.anglesDeg.begin(), b.anglesDeg.end());
							const double p99{ std::max(Percentile(a.distances, 0.99), Percentile(b.distances, 0.99)) };
							const double maxd{ std::max(MaxOf(a.distances), MaxOf(b.distances)) };
							std::printf("[lodvar] %-5s D %6.1f T %.1f: clusters %5llu tris %7zu fill %.2f | dist P99 %.4g (%.2f px) max %.4g (%.2f px) | angle P99 %.1f mean %.2f\n",
								v.name, d, t, clusters, cut.size() / 3, clusters > 0 ? static_cast<double>(cut.size() / 3) / (128.0 * static_cast<double>(clusters)) : 0.0,
								p99, p99 * lodScale / d, maxd, maxd * lodScale / d, Percentile(angles, 0.99), MeanOf(angles));
						}
					}
					std::fflush(stdout);
				}
				return;
			}
		}
	}

	TEST(MeshletErrorAttribution, DISABLED_LodErrorVariantsTop)
	{
		error_attribution::CompareLodErrorVariants("36b9ae09", { 73.0, 254.0 });   // sm_Buildings_02_02_proxy
		error_attribution::CompareLodErrorVariants("86562c1e", { 71.8, 221.0 });   // sm_Buildings_02_01_proxy
		error_attribution::CompareLodErrorVariants("fe47bad8", { 16.9, 31.9 });    // sm_Gondola_01_01
		error_attribution::CompareLodErrorVariants("2598ef50", { 16.3, 30.1 });    // sm_FlowerPot_02_01
		error_attribution::CompareLodErrorVariants("c87e0097", { 19.0, 35.5 });    // sm_Fence_01_02
		error_attribution::CompareLodErrorVariants("924637d4", { 13.7, 22.0 });    // sm_GuardRail_01_06
	}
}

namespace zen::test
{
	// cook 済みの StaticMesh の一覧(GUID・LOD0 三角形数・ページ化・境界)を Samples/Sandbox/Saved/MeshletCookedCatalog.csv へ(§17.5 の Keep の対応づけ用)。
	TEST(MeshletErrorAttribution, DISABLED_DumpCookedCatalog)
	{
		using namespace error_attribution;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
		std::ofstream out{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletCookedCatalog.csv" };
		out << "guid,name,lod0Tris,paged,foliage,minx,miny,minz,maxx,maxy,maxz\n";
		for (const CookedEntry& e : catalog.entries)
		{
			const auto source{ catalog.sourceOf.find(e.hex) };
			out << e.hex << "," << (source != catalog.sourceOf.end() ? source->second.stem().string() : std::string{ "?" }) << "," << e.lod0Triangles << ","
				<< (e.paged ? 1 : 0) << "," << (e.foliage ? 1 : 0);
			for (const float v : e.boundsMin)
			{
				out << "," << v;
			}
			for (const float v : e.boundsMax)
			{
				out << "," << v;
			}
			out << "\n";
		}
		std::printf("[catalog] %zu entries\n", catalog.entries.size());
	}
}

namespace zen::test
{
	// UE と同じ三角形数の切り口(§17.6。三角形数 = UE の Keep の書き出しの数。Ground / LampStreet は c01 の距離の NaniteStats ではなく Keep の数): 資産ごとに同じ距離で T を二分探索して UE の三角形数に合わせ、そのときの T・切り口の段の分布・
	// 根の床(どの T でもこれより減らない)を印字し、切り口を OBJ(位置・法線)で Samples/Sandbox/Saved/a17cut_<guid>.obj に書く。段ごとの誤差の内訳も出す。
	TEST(MeshletErrorAttribution, DISABLED_MatchUeCut)
	{
		using namespace error_attribution;
		struct Target final
		{
			const char* guid;
			double distance;
			uint64_t ueTriangles;
		};
		const Target targets[]{ { "2555a79a2e014344a7a530993ecfd8e2", 20.9, 630 }, { "5dec733b18a0984ab7ad307411a5a064", 23.4, 504 },
			{ "c87e0097b340e541ae0e1a889930ea21", 19.0, 755 }, { "35ca7b3019774b498af776f6287ac63b", 13.6, 5794 },
			{ "0b3be2c57830ee4daa1a76c6197634c9", 14.2, 1512 } };
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		for (const Target& target : targets)
		{
			const auto source{ catalog.sourceOf.find(target.guid) };
			ASSERT_NE(source, catalog.sourceOf.end());
			RenderMeshData mesh{};
			ASSERT_TRUE(RecookFromSource(source->second, false, mesh, nullptr));
			std::vector<uint32_t> levelOf(mesh.meshlets.size(), 0);
			for (const MeshletDagGroup& g : mesh.dagGroups)
			{
				for (const uint32_t m : g.generated)
				{
					levelOf[m] = g.level + 1;
				}
			}
			const double camera[3]{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) - target.distance,
				0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()), 0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const auto project = [&](const float* c, const float radius, const float error)
			{
				const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
				return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
			};
			const auto cutAt = [&](const double threshold, std::vector<uint32_t>& chosen)
			{
				chosen.clear();
				uint64_t triangles{ 0 };
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
					const bool root{ cull.parentError > 1.0e30f };
					if (project(cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold
						&& (root || project(cull.parentCenter, cull.parentRadius, cull.parentError) > threshold))
					{
						chosen.push_back(m);
						triangles += TriangleCountOf(mesh.meshlets[m]);
					}
				}
				return triangles;
			};
			uint64_t rootTriangles{ 0 }, rootClusters{ 0 };
			for (size_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				if (mesh.meshletCullInfo[m].parentError > 1.0e30f)
				{
					++rootClusters;
					rootTriangles += TriangleCountOf(mesh.meshlets[m]);
				}
			}
			std::vector<uint32_t> chosen{};
			const uint64_t base{ cutAt(0.8, chosen) };
			const size_t baseClusters{ chosen.size() };
			double lo{ 0.8 }, hi{ 0.8 };
			for (uint32_t i = 0; i < 60 && cutAt(hi, chosen) > target.ueTriangles; ++i)
			{
				lo = hi;
				hi *= 2.0;
			}
			for (uint32_t i = 0; i < 50; ++i)
			{
				const double mid{ 0.5 * (lo + hi) };
				(cutAt(mid, chosen) > target.ueTriangles ? lo : hi) = mid;
			}
			const uint64_t matched{ cutAt(hi, chosen) };
			std::map<uint32_t, uint32_t> levels{};
			std::vector<uint32_t> cut{};
			for (const uint32_t m : chosen)
			{
				++levels[levelOf[m]];
				AppendClusterTriangles(mesh, m, cut);
			}
			std::printf("[match] %s %s D %.1f | T0.8: %llu tris / %zu cl | roots: %llu cl / %llu tris | UE %llu | T for UE count %.4g -> %llu tris / %zu cl, levels:",
				target.guid, source->second.stem().string().c_str(), target.distance, base, baseClusters, rootClusters, rootTriangles, target.ueTriangles, hi,
				matched, chosen.size());
			for (const auto& [level, count] : levels)
			{
				std::printf(" L%u:%u", level, count);
			}
			std::printf("\n");
			std::ofstream obj{ savedDir / ("a17cut_" + std::string{ target.guid } + ".obj") };
			for (const StaticMeshVertex& v : mesh.vertices)
			{
				obj << "v " << v.position[0] << " " << v.position[1] << " " << v.position[2] << "\n";
			}
			for (const StaticMeshVertex& v : mesh.vertices)
			{
				obj << "vn " << v.normal[0] << " " << v.normal[1] << " " << v.normal[2] << "\n";
			}
			for (size_t t = 0; t + 2 < cut.size(); t += 3)
			{
				obj << "f " << cut[t] + 1 << "//" << cut[t] + 1 << " " << cut[t + 1] + 1 << "//" << cut[t + 1] + 1 << " " << cut[t + 2] + 1 << "//"
					<< cut[t + 2] + 1 << "\n";
			}
			const std::vector<GroupRecord> records{ AuditMesh(mesh) };
			PrintLevelTable(target.guid, records);
			std::fflush(stdout);
		}
	}
}

namespace zen::test
{
	// 属性の取り直し(MeshletCookQuality.md §18)の単体比較: Samples/Sandbox/Saved/MeshletResolveRequest.txt の各行
	// 「<guid> <距離 m> <三角形数> <名前>」について、変種(V3 / 1 点標本 / 範囲平均 / 頂点を動かす + 範囲平均 ほか)ごとに元の資産から cook し直し、
	// 同じ距離で T を二分探索して三角形数を合わせた切り口を Samples/Sandbox/Saved/a18cut_<名前>_<変種>.obj(位置・法線)に書く。
	// 頂点数(cook 後の全体と切り口の一意頂点)と取り直しの診断も印字する。品質の指標は scratchpad の Python(§15 と同じ指標)。
	TEST(MeshletErrorAttribution, DISABLED_AttributeResolveMatchCut)
	{
		using namespace error_attribution;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletResolveRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletResolveRequest.txt が無い";
		}
		struct Variant final
		{
			const char* name;
			MeshletAttributeResolve resolve;
			uint32_t vertexUpdateFromLevel;
			float weldDegrees{ 0.0f };
			bool feedback{ true }; // MeshletBuildOptions::attributeResolveFeedback(既定と同じ)
		};
		const Variant variants[]{ { "V3", MeshletAttributeResolve::Off, 0 }, { "P", MeshletAttributeResolve::Point, 0 },
			{ "F", MeshletAttributeResolve::Fit, 0 }, { "UF", MeshletAttributeResolve::Fit, 1 }, { "U", MeshletAttributeResolve::Off, 1 },
			{ "UP", MeshletAttributeResolve::Point, 1 }, { "UF20", MeshletAttributeResolve::Fit, 1, 20.0f }, { "UF80", MeshletAttributeResolve::Fit, 1, 80.0f },
			{ "Fnf", MeshletAttributeResolve::Fit, 0, 0.0f, false }, { "UFnf", MeshletAttributeResolve::Fit, 1, 0.0f, false },
			{ "UF80nf", MeshletAttributeResolve::Fit, 1, 80.0f, false }, { "F80", MeshletAttributeResolve::Fit, 0, 80.0f } };
		const CookedCatalog catalog{ CollectCookedCatalog(cookedDir) };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string guid{}, name{};
			double distance{ 0.0 };
			uint64_t targetTriangles{ 0 };
			if (!(fields >> guid >> distance >> targetTriangles >> name))
			{
				continue;
			}
			// 5 つ目の欄(省略可)= 回す変種の名前のカンマ区切り。省略は全部。
			std::string only{};
			fields >> only;
			const auto selected = [&](const char* const variantName)
			{
				if (only.empty())
				{
					return true;
				}
				const std::string wanted{ "," + only + "," };
				return wanted.find("," + std::string{ variantName } + ",") != std::string::npos;
			};
			const auto source{ catalog.sourceOf.find(guid) };
			ASSERT_NE(source, catalog.sourceOf.end()) << guid;
			for (const Variant& variant : variants)
			{
				if (!selected(variant.name))
				{
					continue;
				}
				RenderMeshData mesh{};
				const std::u8string sourcePath{ source->second.u8string() };
				ASSERT_TRUE(ReadImportedMeshGeometryFromAsset(sourcePath.c_str(), mesh));
				const size_t sourceVertices{ mesh.vertices.size() };
				MeshletBuildDiagnostics diagnostics{};
				MeshletBuildOptions options{};
				options.attributeResolve = variant.resolve;
				options.vertexUpdateFromLevel = variant.vertexUpdateFromLevel;
				options.attributeResolveWeldDegrees = variant.weldDegrees;
				options.attributeResolveFeedback = variant.feedback;
				options.vertexUpdateNormalWeight = options.normalAttributeWeight; // (b) は法線の重みを今の 0.5 のまま
				options.diagnostics = &diagnostics;
				BuildMeshlets(mesh, options);
				const double camera[3]{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) - distance,
					0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()), 0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
				const auto project = [&](const float* c, const float radius, const float error)
				{
					const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
					return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
				};
				const auto cutAt = [&](const double threshold, std::vector<uint32_t>& chosen)
				{
					chosen.clear();
					uint64_t triangles{ 0 };
					for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
					{
						const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
						const bool root{ cull.parentError > 1.0e30f };
						if (project(cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold
							&& (root || project(cull.parentCenter, cull.parentRadius, cull.parentError) > threshold))
						{
							chosen.push_back(m);
							triangles += TriangleCountOf(mesh.meshlets[m]);
						}
					}
					return triangles;
				};
				std::vector<uint32_t> chosen{};
				double lo{ 0.8 }, hi{ 0.8 };
				for (uint32_t i = 0; i < 60 && cutAt(hi, chosen) > targetTriangles; ++i)
				{
					lo = hi;
					hi *= 2.0;
				}
				for (uint32_t i = 0; i < 50; ++i)
				{
					const double mid{ 0.5 * (lo + hi) };
					(cutAt(mid, chosen) > targetTriangles ? lo : hi) = mid;
				}
				const uint64_t matched{ cutAt(hi, chosen) };
				std::vector<uint32_t> cut{};
				for (const uint32_t m : chosen)
				{
					AppendClusterTriangles(mesh, m, cut);
				}
				std::vector<uint32_t> unique{ cut };
				std::sort(unique.begin(), unique.end());
				unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
				uint64_t corners{ 0 }, unmatched{ 0 }, appended{ 0 }, split{ 0 };
				for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
				{
					corners += level.attributeResolveCorners;
					unmatched += level.attributeResolveUnmatchedCorners;
					appended += level.attributeResolveAppendedVertices;
					split += level.attributeResolveSplitVertices;
				}
				std::printf("[a18] %s %s D %.1f target %llu | T %.4g -> %llu tris / %zu cl | verts total %zu (source %zu, +%.1f%%) cut-unique %zu | weld %.1f deg | "
							"corners %llu unmatched %llu appended %llu split %llu\n",
					name.c_str(), variant.name, distance, targetTriangles, hi, matched, chosen.size(), mesh.vertices.size(), sourceVertices,
					100.0 * (static_cast<double>(mesh.vertices.size()) / static_cast<double>(sourceVertices) - 1.0), unique.size(),
					diagnostics.attributeResolveMeshes > 0 ? diagnostics.attributeResolveWeldDegreesSum / static_cast<double>(diagnostics.attributeResolveMeshes) : 0.0,
					corners, unmatched, appended, split);
				std::ofstream obj{ savedDir / ("a18cut_" + name + "_" + variant.name + ".obj") };
				for (const uint32_t v : unique)
				{
					const StaticMeshVertex& vertex{ mesh.vertices[v] };
					obj << "v " << vertex.position[0] << " " << vertex.position[1] << " " << vertex.position[2] << "\n";
				}
				for (const uint32_t v : unique)
				{
					const StaticMeshVertex& vertex{ mesh.vertices[v] };
					obj << "vn " << vertex.normal[0] << " " << vertex.normal[1] << " " << vertex.normal[2] << "\n";
				}
				for (size_t t = 0; t + 2 < cut.size(); t += 3)
				{
					obj << "f";
					for (uint32_t k = 0; k < 3; ++k)
					{
						const size_t local{ static_cast<size_t>(std::lower_bound(unique.begin(), unique.end(), cut[t + k]) - unique.begin()) + 1 };
						obj << " " << local << "//" << local;
					}
					obj << "\n";
				}
				std::fflush(stdout);
			}
		}
	}
}
