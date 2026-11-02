#include "QuadricSimplify.h"

#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <queue>
#include <tuple>
#include <vector>

namespace zen
{
	namespace
	{
		// 拡張二次形式の次元 = 位置 3 + 重み > 0 の属性(最大 法線 3 + UV0 2 + 色 4 + UV1 2)。
		constexpr uint32_t kMaxAttributeDims{ 11 };
		constexpr uint32_t kMaxDims{ 3 + kMaxAttributeDims };
		constexpr uint32_t kRawAttributeCount{ kMaxAttributeDims };

		// 開いた縁の拘束(縁を含み面に垂直な平面)の重み。三角形の面積に掛ける(Garland 1997 の境界保存)。
		constexpr double kBorderWeight{ 1.0 };
		// 解の判定: ピボットが対角の最大 × これ未満なら特異とみなして候補点(両端・中点)に退避する。
		// @thirdparty Begin - Open3D
		// 以下の 3 つの判断は Open3D の TriangleMesh::SimplifyQuadricDecimation(cpp/open3d/geometry/TriangleMeshSimplification.cpp)に倣う:
		// 縮約の優先度は面積で重み付けした生の二次誤差(正規化しない)、縮約後の面積が前の 0.1% 未満なら退化として捨てる、
		// 開いた縁の拘束(縁を含み面に垂直な平面)の重みは三角形の面積。コードは書き下ろしで、構造は Zen の DAG に合わせている。
		// Copyright (c) 2018-2026 www.open3d.org. MIT License(全文 = 同じフォルダの Open3D.tps)。
		constexpr double kSingularPivot{ 1e-3 }; // 平らな領域(階数落ち)で面内を遠くへ滑る解を採らない
		constexpr double kDegenerateAreaRatioSq{ 1.0e-6 }; // 縮約後の面積が前の 0.1% 未満(面積の 2 乗の比)なら退化
		// @thirdparty End - Open3D
		// 移動量(段の入力の位置からの累積の距離)の 2 乗に掛けて費用へ足す重み。平面や筒の面に沿った滑り(二次形式では 0)で
		// 細い部品が縮んで消えるのを抑える。段の誤差には移動量そのものを下限として使う。
		constexpr double kDriftWeight{ 0.0 };
		// 1 段で頂点が動いてよい距離の上限 = 入力の最大辺長 × これ。細い部品が段の中で縮んで消えるのを防ぐ(止まった部品は prune が
		// 部品の半径を誤差にして消す)。段の誤差は二次誤差の尺度のまま(移動量を誤差にすると縮約の順序でばらつき、切り口の配分が崩れる)。
		constexpr double kMaxDriftEdges{ 1.0e9 };
		// 配置を辺の上に限る(辺に沿った 1 次元の二次誤差の最小化)。辺の外へ置くと辺上で補間した UV がその三角形のテクスチャ写像と
		// 合わずテクスチャが滑る(Venice の窓が崩れた = q7)。辺上なら補間はその三角形の写像と一致する。
		constexpr bool kPlacementOnEdge{ false };
		// 属性を位置と一緒に解く(Hoppe 1999 の拡張二次形式を Hoppe & Marschner 2000 の消去法で: 属性を消去した縮約二次形式で位置を解き、
		// 位置を固定して組ごとに属性を解く)。false = 属性は辺上の補間。特異な組は補間に退避。
		constexpr bool kAttributeSolve{ true };
		// 隣の三角形の法線がこれより回る縮約は捨てる(cos。0.5 = 60°)。裏返り(符号)だけでは、薄い二層(鎧戸の羽根)を頂点が突き抜けて
		// 面が立つ縮約を止められない(Venice q7〜q10 の窓の崩れ)。
		constexpr double kMaxNormalDeviationCos{ 0.5 };
		// 段の誤差(LOD の切り替えに使う値)を位置の二次誤差だけにする(属性の項を入れない。優先度は拡張二次形式のまま)。
		// 属性込みの誤差は切り口を細かい側へ寄せる(q12: T=1 で 6.9M vs meshoptimizer 4.45M)。
		constexpr bool kGeometricStepError{ true };
		// 属性の重みに掛ける係数(§8 q10 の実験用。0.1 にしても同じ三角形数の画質は改善しなかった)。
		constexpr double kAttributeWeightScale{ 1.0 };

		/** n 次元の二次形式 x^T A x + 2 b^T x + c(A は対称)。縮約の優先度と段の誤差に使う(位置 + 重み付き属性)。 */
		struct Quadric final
		{
			std::array<double, kMaxDims * kMaxDims> a{};
			std::array<double, kMaxDims> b{};
			double c{ 0.0 };
			double w{ 0.0 }; // 重み(面積)の和。誤差 / w が距離の 2 乗の次元

			void Add(const Quadric& other, const uint32_t n)
			{
				for (uint32_t i = 0; i < n; ++i)
				{
					for (uint32_t j = 0; j < n; ++j)
					{
						a[i * kMaxDims + j] += other.a[i * kMaxDims + j];
					}
					b[i] += other.b[i];
				}
				c += other.c;
				w += other.w;
			}

			[[nodiscard]] double Evaluate(const double* x, const uint32_t n) const
			{
				double result{ c };
				for (uint32_t i = 0; i < n; ++i)
				{
					double row{ 0.0 };
					for (uint32_t j = 0; j < n; ++j)
					{
						row += a[i * kMaxDims + j] * x[j];
					}
					result += x[i] * row + 2.0 * b[i] * x[i];
				}
				return result;
			}
		};

		/** 位置だけの二次形式(Garland 1997 の平面距離の 2 乗。縮約した頂点を置く位置を解く)。 */
		struct PositionQuadric final
		{
			std::array<double, 9> a{};
			std::array<double, 3> b{};
			double c{ 0.0 };
			double w{ 0.0 };

			[[nodiscard]] double Evaluate(const std::array<double, 3>& p) const
			{
				double result{ c };
				for (uint32_t i = 0; i < 3; ++i)
				{
					double row{ 0.0 };
					for (uint32_t j = 0; j < 3; ++j)
					{
						row += a[i * 3 + j] * p[j];
					}
					result += p[i] * row + 2.0 * b[i] * p[i];
				}
				return result;
			}

			void Add(const PositionQuadric& other)
			{
				w += other.w;
				for (uint32_t i = 0; i < 9; ++i)
				{
					a[i] += other.a[i];
				}
				for (uint32_t i = 0; i < 3; ++i)
				{
					b[i] += other.b[i];
				}
				c += other.c;
			}

			void AddPlane(const std::array<double, 3>& normal, const double d, const double weight)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					for (uint32_t j = 0; j < 3; ++j)
					{
						a[i * 3 + j] += normal[i] * normal[j] * weight;
					}
					b[i] += normal[i] * d * weight;
				}
				c += d * d * weight;
				w += weight;
			}
		};

		struct Wedge final
		{
			uint32_t global{ 0 };   // mesh.vertices の index
			uint32_t pos{ 0 };      // 位置 id
			uint32_t remap{ 0 };    // 併合先(自分なら生きている)
			bool locked{ false };   // Lock: 位置も属性も動かさない
			bool modified{ false }; // 位置か属性が元と変わった(出力で新頂点にする)
			std::array<double, kMaxAttributeDims> attr{};  // 重み付き属性(重み > 0 の成分だけ詰める)
			std::array<float, kRawAttributeCount> raw{};   // 生の属性(全成分)
			Quadric q{};
		};

		struct Position final
		{
			std::array<double, 3> p{};
			std::array<double, 3> original{}; // 入力の位置
			uint32_t canonical{ 0 };          // 入力の positionRemap の代表(位置が動いていなければ出力でもこれ)
			bool locked{ false };
			bool border{ false }; // 入力の開いた縁の上(縁に沿ってしか潰さない = 外周の折れ線を変えない)
			bool alive{ true };
			uint32_t version{ 0 };
			std::vector<uint32_t> tris{};
			std::vector<uint32_t> wedges{};
			PositionQuadric pq{};
			double drift{ 0.0 }; // 段の入力の位置からの累積の移動量の上界
		};

		struct Triangle final
		{
			std::array<uint32_t, 3> w{};
			bool alive{ true };
		};

		struct Candidate final
		{
			double cost{ 0.0 };
			uint32_t a{ 0 };
			uint32_t b{ 0 };
			uint32_t versionA{ 0 };
			uint32_t versionB{ 0 };
			bool operator>(const Candidate& other) const
			{
				return std::tie(cost, a, b) > std::tie(other.cost, other.a, other.b);
			}
		};

		/** 縮約の計画(位置 + ウェッジの組ごとの属性)。 */
		struct CollapsePlan final
		{
			struct Group final
			{
				std::vector<uint32_t> wedges{};                // 併合するウェッジ(根)
				std::array<double, kMaxAttributeDims> attr{};  // 重み付き属性(解)
				std::array<float, kRawAttributeCount> raw{};   // 生の属性(解)
				bool fixed{ false };                           // 固定した頂点を含む(属性はその頂点のまま)
				uint32_t fixedWedge{ 0 };
			};
			std::array<double, 3> p{};
			std::vector<Group> groups{};
			double cost{ 0.0 };      // 優先度(二次形式 + 移動量の罰)
			double geometric{ 0.0 }; // 二次形式の値を重みで割ったもの(距離の 2 乗。段の誤差)
			double raw{ 0.0 };       // 二次形式の生の値(面積で重み付け。優先度)
			double drift{ 0.0 };     // 残す位置の累積の移動量
			bool valid{ false };
		};

		// 部分ピボット付きガウス消去。特異なら false。
		[[nodiscard]] bool SolveDense(std::vector<double>& k, std::vector<double>& r, const uint32_t n)
		{
			double maxDiag{ 0.0 };
			for (uint32_t i = 0; i < n; ++i)
			{
				maxDiag = std::max(maxDiag, std::fabs(k[i * n + i]));
			}
			if (!(maxDiag > 0.0))
			{
				return false;
			}
			for (uint32_t col = 0; col < n; ++col)
			{
				uint32_t pivot{ col };
				for (uint32_t row = col + 1; row < n; ++row)
				{
					if (std::fabs(k[row * n + col]) > std::fabs(k[pivot * n + col]))
					{
						pivot = row;
					}
				}
				if (std::fabs(k[pivot * n + col]) < kSingularPivot * maxDiag)
				{
					return false;
				}
				if (pivot != col)
				{
					for (uint32_t j = 0; j < n; ++j)
					{
						std::swap(k[col * n + j], k[pivot * n + j]);
					}
					std::swap(r[col], r[pivot]);
				}
				const double inv{ 1.0 / k[col * n + col] };
				for (uint32_t row = col + 1; row < n; ++row)
				{
					const double f{ k[row * n + col] * inv };
					if (f == 0.0)
					{
						continue;
					}
					for (uint32_t j = col; j < n; ++j)
					{
						k[row * n + j] -= f * k[col * n + j];
					}
					r[row] -= f * r[col];
				}
			}
			for (uint32_t i = n; i-- > 0;)
			{
				double s{ r[i] };
				for (uint32_t j = i + 1; j < n; ++j)
				{
					s -= k[i * n + j] * r[j];
				}
				r[i] = s / k[i * n + i];
			}
			return true;
		}

		[[nodiscard]] double Dot3(const std::array<double, 3>& a, const std::array<double, 3>& b)
		{
			return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		}

		[[nodiscard]] std::array<double, 3> TriangleNormal(const std::array<double, 3>& p0,
			const std::array<double, 3>& p1, const std::array<double, 3>& p2)
		{
			const double ux{ p1[0] - p0[0] }, uy{ p1[1] - p0[1] }, uz{ p1[2] - p0[2] };
			const double vx{ p2[0] - p0[0] }, vy{ p2[1] - p0[1] }, vz{ p2[2] - p0[2] };
			return { uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx };
		}

		class Simplifier final
		{
		public:
			Simplifier(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap, const std::vector<unsigned char>& lock,
				const std::vector<uint32_t>& indices, const std::vector<float>& weights)
				: _mesh{ mesh }, _positionRemap{ positionRemap }, _weights{ weights }
			{
				_rawCount = static_cast<uint32_t>(std::min<size_t>(weights.size(), kRawAttributeCount));
				for (uint32_t i = 0; i < _rawCount; ++i)
				{
					if (weights[i] > 0.0f)
					{
						_attrDims.push_back(i);
					}
				}
				_m = static_cast<uint32_t>(_attrDims.size());
				_n = 3 + _m;
				BuildTopology(lock, indices);
				BuildQuadrics();
			}

			void Run(const size_t targetIndexCount)
			{
				SeedCandidates();
				while (_aliveTriangles * 3 > targetIndexCount && !_heap.empty())
				{
					const Candidate top{ _heap.top() };
					_heap.pop();
					if (!_positions[top.a].alive || !_positions[top.b].alive
						|| _positions[top.a].version != top.versionA || _positions[top.b].version != top.versionB)
					{
						continue; // 古い候補
					}
					CollapsePlan plan{};
					EvaluateCollapse(top.a, top.b, plan);
					if (!plan.valid)
					{
						continue;
					}
					Collapse(top.a, top.b, plan);
					_maxError2 = std::max(_maxError2, plan.geometric);
					_maxDrift = std::max(_maxDrift, plan.drift);
					PushCandidatesOf(_kept);
				}
			}

			[[nodiscard]] QuadricSimplifyResult Emit()
			{
				QuadricSimplifyResult result{};
				std::vector<uint32_t> wedgeOutput(_wedges.size(), UINT32_MAX);
				std::vector<uint32_t> canonicalOfPos(_positions.size(), UINT32_MAX);
				// 位置が入力から動いていなければ(属性だけ変わった・端点へ潰した・他の頂点が移ってきた)、その位置の代表は入力の代表にする。
				// 別のグループが同じ位置を元の頂点で使うので、代表が食い違うとグループ境界の固定(LockGroupBorders)から漏れてひび割れる。
				// 動いた位置の代表は最初に足した頂点(AppendVertex)。
				for (uint32_t p = 0; p < _positions.size(); ++p)
				{
					if (_positions[p].alive && _positions[p].p == _positions[p].original)
					{
						canonicalOfPos[p] = _positions[p].canonical;
					}
				}
				for (const Triangle& tri : _triangles)
				{
					if (!tri.alive)
					{
						continue;
					}
					for (const uint32_t raw : tri.w)
					{
						const uint32_t w{ Root(raw) };
						if (wedgeOutput[w] == UINT32_MAX)
						{
							wedgeOutput[w] = _wedges[w].modified ? AppendVertex(w, canonicalOfPos) : _wedges[w].global;
						}
						result.indices.push_back(wedgeOutput[w]);
					}
				}
				result.error = static_cast<float>(std::sqrt(std::max(0.0, _maxError2)));
				result.displacement = static_cast<float>(_maxDrift);
				result.appendedVertices = _appended;
				return result;
			}

		private:
			void BuildTopology(const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices)
			{
				// グローバル頂点 → ウェッジ、位置の代表 → 位置 id。
				std::vector<uint32_t> wedgeOfGlobal{};
				std::vector<uint32_t> posOfCanonical{};
				const auto wedgeOf = [&](const uint32_t global) -> uint32_t
				{
					if (global >= wedgeOfGlobal.size())
					{
						wedgeOfGlobal.resize(global + 1, UINT32_MAX);
					}
					if (wedgeOfGlobal[global] != UINT32_MAX)
					{
						return wedgeOfGlobal[global];
					}
					const uint32_t canonical{ _positionRemap[global] };
					if (canonical >= posOfCanonical.size())
					{
						posOfCanonical.resize(canonical + 1, UINT32_MAX);
					}
					if (posOfCanonical[canonical] == UINT32_MAX)
					{
						posOfCanonical[canonical] = static_cast<uint32_t>(_positions.size());
						Position position{};
						const StaticMeshVertex& vertex{ _mesh.vertices[global] };
						position.p = { vertex.position[0], vertex.position[1], vertex.position[2] };
						position.original = position.p;
						position.canonical = canonical;
						_positions.push_back(std::move(position));
					}
					Wedge wedge{};
					wedge.global = global;
					wedge.pos = posOfCanonical[canonical];
					wedge.remap = static_cast<uint32_t>(_wedges.size());
					const unsigned char flags{ global < lock.size() ? lock[global] : static_cast<unsigned char>(0) };
					wedge.locked = (flags & meshopt_SimplifyVertex_Lock) != 0; // 継ぎ目は固定しない(MeshletBoundaryPricing.md D1 / D4 d)
					LoadAttributes(global, wedge);
					_positions[wedge.pos].locked |= wedge.locked;
					_positions[wedge.pos].wedges.push_back(wedge.remap);
					wedgeOfGlobal[global] = wedge.remap;
					_wedges.push_back(std::move(wedge));
					return wedgeOfGlobal[global];
				};
				for (size_t i = 0; i + 2 < indices.size(); i += 3)
				{
					Triangle tri{};
					for (uint32_t k = 0; k < 3; ++k)
					{
						tri.w[k] = wedgeOf(indices[i + k]);
					}
					const uint32_t p0{ _wedges[tri.w[0]].pos };
					const uint32_t p1{ _wedges[tri.w[1]].pos };
					const uint32_t p2{ _wedges[tri.w[2]].pos };
					if (p0 == p1 || p1 == p2 || p0 == p2)
					{
						continue; // 退化三角形は入力から落とす
					}
					const uint32_t t{ static_cast<uint32_t>(_triangles.size()) };
					_positions[p0].tris.push_back(t);
					_positions[p1].tris.push_back(t);
					_positions[p2].tris.push_back(t);
					_triangles.push_back(tri);
				}
				_aliveTriangles = _triangles.size();
				for (const Triangle& tri : _triangles)
				{
					for (uint32_t k = 0; k < 3; ++k)
					{
						const std::array<double, 3>& p0{ _positions[_wedges[tri.w[k]].pos].p };
						const std::array<double, 3>& p1{ _positions[_wedges[tri.w[(k + 1) % 3]].pos].p };
						const std::array<double, 3> d{ p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
						_maxInputEdge = std::max(_maxInputEdge, std::sqrt(Dot3(d, d)));
					}
				}
			}

			void LoadAttributes(const uint32_t global, Wedge& wedge) const
			{
				const StaticMeshVertex& vertex{ _mesh.vertices[global] };
				std::array<float, kRawAttributeCount> raw{};
				uint32_t k{ 0 };
				raw[k++] = vertex.normal[0];
				raw[k++] = vertex.normal[1];
				raw[k++] = vertex.normal[2];
				raw[k++] = vertex.uv[0];
				raw[k++] = vertex.uv[1];
				const bool hasExtended{ global < _mesh.vertexAttributes.size() };
				const bool color{ (_mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
				const bool uv1{ (_mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
				if (color)
				{
					for (uint32_t c = 0; c < 4; ++c)
					{
						raw[k++] = hasExtended ? static_cast<float>(_mesh.vertexAttributes[global].color0[c]) / 255.0f : 1.0f;
					}
				}
				if (uv1)
				{
					raw[k++] = hasExtended ? _mesh.vertexAttributes[global].uv1[0] : 0.0f;
					raw[k++] = hasExtended ? _mesh.vertexAttributes[global].uv1[1] : 0.0f;
				}
				wedge.raw = raw;
				for (uint32_t d = 0; d < _m; ++d)
				{
					wedge.attr[d] = static_cast<double>(raw[_attrDims[d]]) * static_cast<double>(_weights[_attrDims[d]]) * kAttributeWeightScale;
				}
			}

			void FillPoint(const Wedge& wedge, double* x) const
			{
				const Position& position{ _positions[wedge.pos] };
				x[0] = position.p[0];
				x[1] = position.p[1];
				x[2] = position.p[2];
				for (uint32_t d = 0; d < _m; ++d)
				{
					x[3 + d] = wedge.attr[d];
				}
			}

			[[nodiscard]] static double Dot(const double* a, const double* b, const uint32_t n)
			{
				double s{ 0.0 };
				for (uint32_t i = 0; i < n; ++i)
				{
					s += a[i] * b[i];
				}
				return s;
			}

			void BuildQuadrics()
			{
				// 三角形ごとに (1) 拡張二次形式(位置 + 重み付き属性の空間で、三角形が張る平面からの距離の 2 乗。面積で重み付け)をウェッジへ、
				// (2) 位置の平面二次形式を位置へ。
				std::array<double, kMaxDims> q0{}, q1{}, q2{}, e1{}, e2{};
				for (const Triangle& tri : _triangles)
				{
					const std::array<double, 3>& p0{ _positions[_wedges[tri.w[0]].pos].p };
					const std::array<double, 3>& p1{ _positions[_wedges[tri.w[1]].pos].p };
					const std::array<double, 3>& p2{ _positions[_wedges[tri.w[2]].pos].p };
					std::array<double, 3> normal{ TriangleNormal(p0, p1, p2) };
					const double doubleArea{ std::sqrt(Dot3(normal, normal)) };
					const double area{ 0.5 * doubleArea };
					if (!(area > 0.0))
					{
						continue;
					}
					for (double& v : normal)
					{
						v /= doubleArea;
					}
					PositionQuadric plane{};
					plane.AddPlane(normal, -Dot3(normal, p0), area);
					for (const uint32_t w : tri.w)
					{
						_positions[_wedges[w].pos].pq.Add(plane);
					}

					FillPoint(_wedges[tri.w[0]], q0.data());
					FillPoint(_wedges[tri.w[1]], q1.data());
					FillPoint(_wedges[tri.w[2]], q2.data());
					for (uint32_t i = 0; i < _n; ++i)
					{
						e1[i] = q1[i] - q0[i];
					}
					const double len1{ std::sqrt(Dot(e1.data(), e1.data(), _n)) };
					if (!(len1 > 0.0))
					{
						continue;
					}
					for (uint32_t i = 0; i < _n; ++i)
					{
						e1[i] /= len1;
						e2[i] = q2[i] - q0[i];
					}
					const double proj{ Dot(e2.data(), e1.data(), _n) };
					for (uint32_t i = 0; i < _n; ++i)
					{
						e2[i] -= proj * e1[i];
					}
					const double len2{ std::sqrt(Dot(e2.data(), e2.data(), _n)) };
					if (!(len2 > 0.0))
					{
						continue;
					}
					for (uint32_t i = 0; i < _n; ++i)
					{
						e2[i] /= len2;
					}
					Quadric q{};
					const double d1{ Dot(q0.data(), e1.data(), _n) };
					const double d2{ Dot(q0.data(), e2.data(), _n) };
					for (uint32_t i = 0; i < _n; ++i)
					{
						for (uint32_t j = 0; j < _n; ++j)
						{
							const double identity{ i == j ? 1.0 : 0.0 };
							q.a[i * kMaxDims + j] = (identity - e1[i] * e1[j] - e2[i] * e2[j]) * area;
						}
						q.b[i] = (d1 * e1[i] + d2 * e2[i] - q0[i]) * area;
					}
					q.c = (Dot(q0.data(), q0.data(), _n) - d1 * d1 - d2 * d2) * area;
					q.w = area;
					for (const uint32_t w : tri.w)
					{
						_wedges[w].q.Add(q, _n);
					}
				}
				// 開いた縁(位置の辺を 1 枚しか使わない)の拘束: 縁を含み面に垂直な平面を、配置・誤差と優先度の両方に足す。縁の頂点と辺も記録する。
				struct EdgeUse final
				{
					uint32_t a, b, tri;
				};
				std::vector<EdgeUse> edges{};
				edges.reserve(_triangles.size() * 3);
				for (uint32_t t = 0; t < _triangles.size(); ++t)
				{
					const Triangle& tri{ _triangles[t] };
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t a{ _wedges[tri.w[k]].pos };
						const uint32_t b{ _wedges[tri.w[(k + 1) % 3]].pos };
						edges.push_back(EdgeUse{ std::min(a, b), std::max(a, b), t });
					}
				}
				std::sort(edges.begin(), edges.end(), [](const EdgeUse& x, const EdgeUse& y)
				{
					return std::tie(x.a, x.b, x.tri) < std::tie(y.a, y.b, y.tri);
				});
				_borderEdges.clear();
				for (size_t i = 0; i < edges.size();)
				{
					size_t j{ i };
					while (j < edges.size() && edges[j].a == edges[i].a && edges[j].b == edges[i].b)
					{
						++j;
					}
					if (j - i > 2)
					{
						// 3 枚以上が使う辺(辺多様体でない。sloppy 退避の出力などに出る)の頂点は動かさない(meshoptimizer と同じ)。
						_positions[edges[i].a].locked = true;
						_positions[edges[i].b].locked = true;
					}
					if (j - i == 1)
					{
						_positions[edges[i].a].border = true;
						_positions[edges[i].b].border = true;
						_borderEdges.emplace_back(edges[i].a, edges[i].b);
						AddBorderConstraint(edges[i].a, edges[i].b, edges[i].tri);
					}
					i = j;
				}
			}

			void AddBorderConstraint(const uint32_t a, const uint32_t b, const uint32_t t)
			{
				const Triangle& tri{ _triangles[t] };
				const std::array<double, 3> normal{ TriangleNormal(_positions[_wedges[tri.w[0]].pos].p,
					_positions[_wedges[tri.w[1]].pos].p, _positions[_wedges[tri.w[2]].pos].p) };
				const std::array<double, 3>& pa{ _positions[a].p };
				const std::array<double, 3>& pb{ _positions[b].p };
				const std::array<double, 3> edge{ pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
				std::array<double, 3> plane{ edge[1] * normal[2] - edge[2] * normal[1], edge[2] * normal[0] - edge[0] * normal[2],
					edge[0] * normal[1] - edge[1] * normal[0] };
				const double len{ std::sqrt(Dot3(plane, plane)) };
				if (!(len > 0.0))
				{
					return;
				}
				for (double& v : plane)
				{
					v /= len;
				}
				const std::array<double, 3> triNormal{ normal };
				const double weight{ kBorderWeight * 0.5 * std::sqrt(Dot3(triNormal, triNormal)) }; // 三角形の面積
				PositionQuadric constraint{};
				constraint.AddPlane(plane, -Dot3(plane, pa), weight);
				_positions[a].pq.Add(constraint);
				_positions[b].pq.Add(constraint);
				// PlanCost と属性を消去した配置はウェッジの q を使う。位置の項だけを同じ係数で足し、面積の分母 q.w は増やさない。
				Quadric extended{};
				for (uint32_t i = 0; i < 3; ++i)
				{
					for (uint32_t j = 0; j < 3; ++j)
					{
						extended.a[i * kMaxDims + j] = constraint.a[i * 3 + j];
					}
					extended.b[i] = constraint.b[i];
				}
				extended.c = constraint.c;
				for (const uint32_t w : tri.w)
				{
					if (_wedges[w].pos == a || _wedges[w].pos == b)
					{
						// この境界辺を使う面のウェッジにだけ足す。同じ位置の別ウェッジへ重複させない。
						_wedges[w].q.Add(extended, _n);
					}
				}
			}

			[[nodiscard]] uint32_t Root(uint32_t w) const
			{
				while (_wedges[w].remap != w)
				{
					w = _wedges[w].remap;
				}
				return w;
			}

			void SeedCandidates()
			{
				std::vector<std::pair<uint32_t, uint32_t>> edges{};
				for (const Triangle& tri : _triangles)
				{
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t a{ _wedges[tri.w[k]].pos };
						const uint32_t b{ _wedges[tri.w[(k + 1) % 3]].pos };
						edges.emplace_back(std::min(a, b), std::max(a, b));
					}
				}
				std::sort(edges.begin(), edges.end());
				edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
				for (const auto& [a, b] : edges)
				{
					PushCandidate(a, b);
				}
			}

			void PushCandidatesOf(const uint32_t pos)
			{
				std::vector<uint32_t> neighbours{};
				for (const uint32_t t : _positions[pos].tris)
				{
					if (!_triangles[t].alive)
					{
						continue;
					}
					for (const uint32_t w : _triangles[t].w)
					{
						const uint32_t other{ _wedges[Root(w)].pos };
						if (other != pos)
						{
							neighbours.push_back(other);
						}
					}
				}
				std::sort(neighbours.begin(), neighbours.end());
				neighbours.erase(std::unique(neighbours.begin(), neighbours.end()), neighbours.end());
				for (const uint32_t other : neighbours)
				{
					PushCandidate(std::min(pos, other), std::max(pos, other));
				}
			}

			void PushCandidate(const uint32_t a, const uint32_t b)
			{
				CollapsePlan plan{};
				EvaluateCollapse(a, b, plan);
				if (!plan.valid)
				{
					return;
				}
				_heap.push(Candidate{ plan.cost, a, b, _positions[a].version, _positions[b].version });
			}

			// ウェッジの組(a 側と b 側で同じ三角形に乗る = 同じ属性チャート)を作る。
			void BuildGroups(const uint32_t a, const uint32_t b, CollapsePlan& plan) const
			{
				std::vector<uint32_t> members{};
				for (const uint32_t pos : { a, b })
				{
					for (const uint32_t w : _positions[pos].wedges)
					{
						if (_wedges[w].remap == w)
						{
							members.push_back(w);
						}
					}
				}
				std::vector<uint32_t> group(members.size());
				for (uint32_t i = 0; i < members.size(); ++i)
				{
					group[i] = i;
				}
				const auto indexOf = [&](const uint32_t w) -> uint32_t
				{
					for (uint32_t i = 0; i < members.size(); ++i)
					{
						if (members[i] == w)
						{
							return i;
						}
					}
					return UINT32_MAX;
				};
				const auto find = [&](uint32_t i)
				{
					while (group[i] != i)
					{
						i = group[i];
					}
					return i;
				};
				for (const uint32_t t : _positions[a].tris)
				{
					const Triangle& tri{ _triangles[t] };
					if (!tri.alive)
					{
						continue;
					}
					uint32_t wa{ UINT32_MAX }, wb{ UINT32_MAX };
					for (const uint32_t raw : tri.w)
					{
						const uint32_t w{ Root(raw) };
						if (_wedges[w].pos == a)
						{
							wa = w;
						}
						else if (_wedges[w].pos == b)
						{
							wb = w;
						}
					}
					if (wa == UINT32_MAX || wb == UINT32_MAX)
					{
						continue;
					}
					const uint32_t ra{ find(indexOf(wa)) };
					const uint32_t rb{ find(indexOf(wb)) };
					if (ra != rb)
					{
						group[std::max(ra, rb)] = std::min(ra, rb);
					}
				}
				std::vector<uint32_t> groupIndex(members.size(), UINT32_MAX);
				for (uint32_t i = 0; i < members.size(); ++i)
				{
					const uint32_t r{ find(i) };
					if (groupIndex[r] == UINT32_MAX)
					{
						groupIndex[r] = static_cast<uint32_t>(plan.groups.size());
						plan.groups.emplace_back();
					}
					CollapsePlan::Group& g{ plan.groups[groupIndex[r]] };
					g.wedges.push_back(members[i]);
					if (_wedges[members[i]].locked && !g.fixed)
					{
						g.fixed = true;
						g.fixedWedge = members[i];
					}
				}
			}

			[[nodiscard]] bool FlipsTriangles(const uint32_t a, const uint32_t b, const std::array<double, 3>& p) const
			{
				for (const uint32_t pos : { a, b })
				{
					for (const uint32_t t : _positions[pos].tris)
					{
						const Triangle& tri{ _triangles[t] };
						if (!tri.alive)
						{
							continue;
						}
						std::array<std::array<double, 3>, 3> before{};
						std::array<std::array<double, 3>, 3> after{};
						bool hasA{ false }, hasB{ false };
						for (uint32_t k = 0; k < 3; ++k)
						{
							const uint32_t q{ _wedges[Root(tri.w[k])].pos };
							before[k] = _positions[q].p;
							after[k] = (q == a || q == b) ? p : _positions[q].p;
							hasA |= q == a;
							hasB |= q == b;
						}
						if (hasA && hasB)
						{
							continue; // 消える三角形
						}
						const std::array<double, 3> n0{ TriangleNormal(before[0], before[1], before[2]) };
						const std::array<double, 3> n1{ TriangleNormal(after[0], after[1], after[2]) };
						const double l0{ Dot3(n0, n0) };
						const double l1{ Dot3(n1, n1) };
						if (!(l1 > kDegenerateAreaRatioSq * l0) || Dot3(n0, n1) <= kMaxNormalDeviationCos * std::sqrt(l0 * l1))
						{
							return true;
						}
					}
				}
				return false;
			}

			// 組の属性を決める: 固定なら固定した頂点のまま、両側があれば辺上の補間(t)、片側だけなら自分のまま。
			void FillGroupAttributes(const uint32_t a, const double t, CollapsePlan::Group& g) const
			{
				if (g.fixed)
				{
					g.attr = _wedges[g.fixedWedge].attr;
					g.raw = _wedges[g.fixedWedge].raw;
					return;
				}
				const Wedge* sideA{ nullptr };
				const Wedge* sideB{ nullptr };
				for (const uint32_t w : g.wedges)
				{
					const Wedge& wedge{ _wedges[w] };
					if (wedge.pos == a && sideA == nullptr)
					{
						sideA = &wedge;
					}
					else if (wedge.pos != a && sideB == nullptr)
					{
						sideB = &wedge;
					}
				}
				if (sideA != nullptr && sideB != nullptr)
				{
					for (uint32_t d = 0; d < _m; ++d)
					{
						g.attr[d] = (1.0 - t) * sideA->attr[d] + t * sideB->attr[d];
					}
					for (uint32_t i = 0; i < _rawCount; ++i)
					{
						g.raw[i] = static_cast<float>((1.0 - t) * sideA->raw[i] + t * sideB->raw[i]);
					}
					return;
				}
				const Wedge& own{ sideA != nullptr ? *sideA : *sideB };
				g.attr = own.attr;
				g.raw = own.raw;
			}

			// 位置 p を固定して組の属性を解く(A_ss s = -(A_sp p + b_s))。特異なら false(呼び出し側が補間のまま使う)。
			[[nodiscard]] bool SolveGroupAttributes(const Quadric& q, const std::array<double, 3>& p, CollapsePlan::Group& g) const
			{
				if (_m == 0 || g.fixed)
				{
					return false;
				}
				std::vector<double> k(static_cast<size_t>(_m) * _m);
				std::vector<double> r(_m);
				for (uint32_t i = 0; i < _m; ++i)
				{
					for (uint32_t j = 0; j < _m; ++j)
					{
						k[i * _m + j] = q.a[(3 + i) * kMaxDims + (3 + j)];
					}
					double s{ q.b[3 + i] };
					for (uint32_t j = 0; j < 3; ++j)
					{
						s += q.a[(3 + i) * kMaxDims + j] * p[j];
					}
					r[i] = -s;
				}
				if (!SolveDense(k, r, _m))
				{
					return false;
				}
				for (uint32_t d = 0; d < _m; ++d)
				{
					g.attr[d] = r[d];
					g.raw[_attrDims[d]] = static_cast<float>(r[d] / (static_cast<double>(_weights[_attrDims[d]]) * kAttributeWeightScale));
				}
				return true;
			}

			// 属性を消去した縮約二次形式(Schur 補元)を位置の二次形式へ足す: App - Aps Ass^-1 Asp, bp - Aps Ass^-1 bs。特異な組は位置の項だけ。
			void AddReducedQuadric(const Quadric& q, PositionQuadric& out) const
			{
				// Ass^-1 Asp と Ass^-1 bs を列ごとに解く。
				std::array<std::array<double, kMaxAttributeDims>, 4> columns{}; // 0..2 = Asp の列, 3 = bs
				bool ok{ _m > 0 };
				for (uint32_t col = 0; col < 4 && ok; ++col)
				{
					std::vector<double> k(static_cast<size_t>(_m) * _m);
					std::vector<double> r(_m);
					for (uint32_t i = 0; i < _m; ++i)
					{
						for (uint32_t j = 0; j < _m; ++j)
						{
							k[i * _m + j] = q.a[(3 + i) * kMaxDims + (3 + j)];
						}
						r[i] = col < 3 ? q.a[(3 + i) * kMaxDims + col] : q.b[3 + i];
					}
					ok = SolveDense(k, r, _m);
					for (uint32_t i = 0; i < _m && ok; ++i)
					{
						columns[col][i] = r[i];
					}
				}
				for (uint32_t i = 0; i < 3; ++i)
				{
					for (uint32_t j = 0; j < 3; ++j)
					{
						double v{ q.a[i * kMaxDims + j] };
						if (ok)
						{
							for (uint32_t d = 0; d < _m; ++d)
							{
								v -= q.a[i * kMaxDims + 3 + d] * columns[j][d];
							}
						}
						out.a[i * 3 + j] += v;
					}
					double v{ q.b[i] };
					if (ok)
					{
						for (uint32_t d = 0; d < _m; ++d)
						{
							v -= q.a[i * kMaxDims + 3 + d] * columns[3][d];
						}
					}
					out.b[i] += v;
				}
				out.c += q.c;
			}

			// 計画の費用 = 組ごとの拡張二次形式の和(面積で重み付けした生の値 = Garland–Heckbert の優先度。小さい三角形の縮約が先)。
			// outWeight に重み(面積)の和を返す(段の誤差はこれで割って距離の 2 乗の次元へ戻す)。
			[[nodiscard]] double PlanCost(const std::vector<Quadric>& quadrics, const CollapsePlan& plan, double& outWeight) const
			{
				double sum{ 0.0 };
				double weight{ 0.0 };
				std::array<double, kMaxDims> x{};
				for (uint32_t g = 0; g < plan.groups.size(); ++g)
				{
					x[0] = plan.p[0];
					x[1] = plan.p[1];
					x[2] = plan.p[2];
					for (uint32_t d = 0; d < _m; ++d)
					{
						x[3 + d] = plan.groups[g].attr[d];
					}
					sum += quadrics[g].Evaluate(x.data(), _n);
					weight += quadrics[g].w;
				}
				outWeight = weight;
				return sum;
			}

			// 消える三角形(a と b を持つ)の第 3 頂点が、他に三角形を持たない = その縮約で部品が消える。meshoptimizer 同様に潰さない
			// (孤立した小部品は PruneFreeComponents が部品の半径を誤差にして消す)。
			[[nodiscard]] bool RemovesLastTriangle(const uint32_t a, const uint32_t b) const
			{
				for (const uint32_t t : _positions[a].tris)
				{
					const Triangle& tri{ _triangles[t] };
					if (!tri.alive)
					{
						continue;
					}
					uint32_t third{ UINT32_MAX };
					bool hasB{ false };
					for (const uint32_t w : tri.w)
					{
						const uint32_t pos{ _wedges[Root(w)].pos };
						if (pos == b)
						{
							hasB = true;
						}
						else if (pos != a)
						{
							third = pos;
						}
					}
					if (!hasB || third == UINT32_MAX)
					{
						continue;
					}
					bool keepsOne{ false };
					for (const uint32_t u : _positions[third].tris)
					{
						if (!_triangles[u].alive || u == t)
						{
							continue;
						}
						bool ua{ false }, ub{ false };
						for (const uint32_t w : _triangles[u].w)
						{
							const uint32_t pos{ _wedges[Root(w)].pos };
							ua |= pos == a;
							ub |= pos == b;
						}
						if (!(ua && ub))
						{
							keepsOne = true;
							break;
						}
					}
					if (!keepsOne)
					{
						return true;
					}
				}
				return false;
			}

			// 縮約で消える三角形(a と b を持つ)が固定同士の辺を持ち、その辺を覆う三角形が縮約の後に残らないなら潰さない。
			// 固定同士の辺はグループの外周(隣のグループと共有)で、隣は三角形を残すので、こちらが失うとひび割れる。
			[[nodiscard]] bool LosesLockedEdge(const uint32_t a, const uint32_t b) const
			{
				for (const uint32_t t : _positions[a].tris)
				{
					const Triangle& tri{ _triangles[t] };
					if (!tri.alive)
					{
						continue;
					}
					std::array<uint32_t, 3> q{};
					bool hasB{ false };
					for (uint32_t k = 0; k < 3; ++k)
					{
						q[k] = _wedges[Root(tri.w[k])].pos;
						hasB |= q[k] == b;
					}
					if (!hasB)
					{
						continue; // 消えない
					}
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t e0{ q[k] }, e1{ q[(k + 1) % 3] };
						if (!_positions[e0].locked || !_positions[e1].locked)
						{
							continue;
						}
						// 辺の片方は a か b(両方固定なら潰さないので、もう片方 third は a・b 以外)。縮約の後にその辺を覆えるのは
						// third と a または b を持ち、消えない三角形。
						const uint32_t third{ (e0 == a || e0 == b) ? e1 : e0 };
						bool covered{ false };
						for (const uint32_t pos : { a, b })
						{
							for (const uint32_t u : _positions[pos].tris)
							{
								const Triangle& other{ _triangles[u] };
								if (!other.alive || u == t)
								{
									continue;
								}
								bool ua{ false }, ub{ false }, uThird{ false };
								for (const uint32_t w : other.w)
								{
									const uint32_t p{ _wedges[Root(w)].pos };
									ua |= p == a;
									ub |= p == b;
									uThird |= p == third;
								}
								if (uThird && (ua || ub) && !(ua && ub))
								{
									covered = true;
									break;
								}
							}
							if (covered)
							{
								break;
							}
						}
						if (!covered)
						{
							return true;
						}
					}
				}
				return false;
			}

			// リンク条件(Dey ら 1999): a と b の共通の隣が、消える三角形の第 3 頂点だけなら辺縮約は位相を保つ。それ以外の共通の隣が
			// あると縮約で辺多様体でなくなる(重なる三角形・3 枚以上が使う辺)。段を重ねると折り返しが積み上がるので潰さない。
			[[nodiscard]] bool ViolatesLinkCondition(const uint32_t a, const uint32_t b) const
			{
				std::vector<uint32_t> neighboursA{}, neighboursB{}, thirds{};
				const auto collect = [&](const uint32_t pos, const uint32_t other, std::vector<uint32_t>& out)
				{
					for (const uint32_t t : _positions[pos].tris)
					{
						const Triangle& tri{ _triangles[t] };
						if (!tri.alive)
						{
							continue;
						}
						std::array<uint32_t, 3> q{};
						bool hasOther{ false };
						for (uint32_t k = 0; k < 3; ++k)
						{
							q[k] = _wedges[Root(tri.w[k])].pos;
							hasOther |= q[k] == other;
						}
						for (const uint32_t p : q)
						{
							if (p != pos && p != other)
							{
								out.push_back(p);
								if (hasOther && pos == a)
								{
									thirds.push_back(p);
								}
							}
						}
					}
					std::sort(out.begin(), out.end());
					out.erase(std::unique(out.begin(), out.end()), out.end());
				};
				collect(a, b, neighboursA);
				collect(b, a, neighboursB);
				std::sort(thirds.begin(), thirds.end());
				thirds.erase(std::unique(thirds.begin(), thirds.end()), thirds.end());
				std::vector<uint32_t> common{};
				std::set_intersection(neighboursA.begin(), neighboursA.end(), neighboursB.begin(), neighboursB.end(), std::back_inserter(common));
				return common != thirds;
			}

			[[nodiscard]] bool IsBorderEdge(const uint32_t a, const uint32_t b) const
			{
				return std::binary_search(_borderEdges.begin(), _borderEdges.end(), std::make_pair(std::min(a, b), std::max(a, b)));
			}

			void EvaluateCollapse(const uint32_t a, const uint32_t b, CollapsePlan& plan) const
			{
				plan = CollapsePlan{};
				const Position& pa{ _positions[a] };
				const Position& pb{ _positions[b] };
				if ((pa.locked && pb.locked) || ViolatesLinkCondition(a, b) || RemovesLastTriangle(a, b) || LosesLockedEdge(a, b))
				{
					return;
				}
				CollapsePlan base{};
				BuildGroups(a, b, base);
				if (base.groups.empty())
				{
					return;
				}
				// 端点ごとに「相手の位置へ動いてよいか」: Lock は動かない。開いた縁の頂点は縁の辺に沿ってだけ(外周の折れ線を変えない)。
				// 継ぎ目の頂点は固定しない(またいだ分の属性差は拡張二次形式の費用に入る。MeshletBoundaryPricing.md D1 / D4 d)。
				const bool alongBorder{ IsBorderEdge(a, b) };
				const bool pinnedA{ pa.locked || pa.border };
				const bool pinnedB{ pb.locked || pb.border };
				const bool aCanMoveToB{ !pa.locked && (!pa.border || alongBorder) };
				const bool bCanMoveToA{ !pb.locked && (!pb.border || alongBorder) };
				std::vector<std::array<double, 3>> candidates{};
				if (!pinnedA && !pinnedB)
				{
					// 両方自由: 位置の二次形式(a + b)の最小解 + 両端 + 中点。最小解は a・b に触れる三角形の AABB に閉じ込める
					// (遠くへ飛ぶ解とメッシュ AABB の外を防ぐ)。
					PositionQuadric sum{};
					if (kAttributeSolve && _m > 0)
					{
						// 組ごとの拡張二次形式から属性を消去した縮約形(固定の組は属性を固定値で代入 = 位置の項だけに畳む)。
						for (uint32_t g = 0; g < base.groups.size(); ++g)
						{
							Quadric qg{};
							for (const uint32_t w : base.groups[g].wedges)
							{
								qg.Add(_wedges[w].q, _n);
							}
							AddReducedQuadric(qg, sum);
						}
					}
					else
					{
						sum = pa.pq;
						sum.Add(pb.pq);
					}
					std::vector<double> k(sum.a.begin(), sum.a.end());
					std::vector<double> r{ -sum.b[0], -sum.b[1], -sum.b[2] };
					if (kPlacementOnEdge)
					{
						// p(t) = a + t (b - a) で Q(p) を最小にする t(閉形式)。
						const std::array<double, 3> d{ pb.p[0] - pa.p[0], pb.p[1] - pa.p[1], pb.p[2] - pa.p[2] };
						std::array<double, 3> ad{};
						std::array<double, 3> aa{};
						for (uint32_t i = 0; i < 3; ++i)
						{
							for (uint32_t j = 0; j < 3; ++j)
							{
								ad[i] += sum.a[i * 3 + j] * d[j];
								aa[i] += sum.a[i * 3 + j] * pa.p[j];
							}
						}
						const double denominator{ Dot3(d, ad) };
						if (denominator > 0.0)
						{
							const double t{ std::clamp(-(Dot3(d, aa) + Dot3(d, sum.b)) / denominator, 0.0, 1.0) };
							candidates.push_back(std::array<double, 3>{ pa.p[0] + t * d[0], pa.p[1] + t * d[1], pa.p[2] + t * d[2] });
						}
					}
					else if (SolveDense(k, r, 3))
					{
						std::array<double, 3> boxMin{ DBL_MAX, DBL_MAX, DBL_MAX };
						std::array<double, 3> boxMax{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
						for (const uint32_t pos : { a, b })
						{
							for (const uint32_t t0 : _positions[pos].tris)
							{
								if (!_triangles[t0].alive)
								{
									continue;
								}
								for (const uint32_t w : _triangles[t0].w)
								{
									const std::array<double, 3>& q{ _positions[_wedges[Root(w)].pos].p };
									for (uint32_t i = 0; i < 3; ++i)
									{
										boxMin[i] = std::min(boxMin[i], q[i]);
										boxMax[i] = std::max(boxMax[i], q[i]);
									}
								}
							}
						}
						// 局所 AABB の外へ出た解は採らない(階数落ちで面内を滑った解)。
						if (r[0] >= boxMin[0] && r[0] <= boxMax[0] && r[1] >= boxMin[1] && r[1] <= boxMax[1] && r[2] >= boxMin[2] && r[2] <= boxMax[2])
						{
							candidates.push_back(std::array<double, 3>{ r[0], r[1], r[2] });
						}
					}
					candidates.push_back(pa.p);
					candidates.push_back(pb.p);
					candidates.push_back({ 0.5 * (pa.p[0] + pb.p[0]), 0.5 * (pa.p[1] + pb.p[1]), 0.5 * (pa.p[2] + pb.p[2]) });
				}
				else
				{
					// どちらかが動かせない: 動いてよい側だけが相手の端点へ移る。
					if (bCanMoveToA)
					{
						candidates.push_back(pa.p);
					}
					if (aCanMoveToB)
					{
						candidates.push_back(pb.p);
					}
				}
				if (candidates.empty())
				{
					return;
				}
				std::vector<Quadric> quadrics(base.groups.size());
				for (uint32_t g = 0; g < base.groups.size(); ++g)
				{
					for (const uint32_t w : base.groups[g].wedges)
					{
						quadrics[g].Add(_wedges[w].q, _n);
					}
				}
				const std::array<double, 3> ab{ pb.p[0] - pa.p[0], pb.p[1] - pa.p[1], pb.p[2] - pa.p[2] };
				const double abLen{ Dot3(ab, ab) };
				CollapsePlan best{};
				bool haveBest{ false };
				for (const std::array<double, 3>& p : candidates)
				{
					CollapsePlan trial{ base };
					trial.p = p;
					const std::array<double, 3> ap{ p[0] - pa.p[0], p[1] - pa.p[1], p[2] - pa.p[2] };
					const double t{ abLen > 0.0 ? std::clamp(Dot3(ap, ab) / abLen, 0.0, 1.0) : 0.5 };
					for (uint32_t g = 0; g < trial.groups.size(); ++g)
					{
						FillGroupAttributes(a, t, trial.groups[g]);
						if (kAttributeSolve)
						{
							[[maybe_unused]] const bool solved{ SolveGroupAttributes(quadrics[g], p, trial.groups[g]) }; // 特異なら補間のまま
						}
					}
					double weight{ 0.0 };
					const double raw{ PlanCost(quadrics, trial, weight) };
					trial.geometric = weight > 0.0 ? raw / weight : 0.0;
					trial.raw = raw;
					const std::array<double, 3> da{ p[0] - pa.p[0], p[1] - pa.p[1], p[2] - pa.p[2] };
					const std::array<double, 3> db{ p[0] - pb.p[0], p[1] - pb.p[1], p[2] - pb.p[2] };
					trial.drift = std::max(pa.drift + std::sqrt(Dot3(da, da)), pb.drift + std::sqrt(Dot3(db, db)));
					trial.cost = trial.raw + kDriftWeight * trial.drift * trial.drift;
					if (!std::isfinite(trial.cost) || trial.drift > kMaxDriftEdges * _maxInputEdge || FlipsTriangles(a, b, p))
					{
						continue;
					}
					if (!haveBest || trial.cost < best.cost)
					{
						best = trial;
						haveBest = true;
					}
				}
				if (!haveBest)
				{
					return;
				}
				plan = best;
				plan.cost = std::max(plan.cost, 0.0);
				if (kGeometricStepError)
				{
					PositionQuadric geometric{ pa.pq };
					geometric.Add(pb.pq);
					plan.geometric = geometric.w > 0.0 ? std::max(0.0, geometric.Evaluate(plan.p) / geometric.w) : 0.0;
				}
				plan.valid = true;
			}

			void Collapse(const uint32_t a, const uint32_t b, const CollapsePlan& plan)
			{
				// 残す位置 = Lock の側 > 計画の位置と一致する側 > b。
				uint32_t kept{ b };
				if (_positions[a].locked)
				{
					kept = a;
				}
				else if (!_positions[b].locked && _positions[a].p == plan.p && _positions[b].p != plan.p)
				{
					kept = a;
				}
				const uint32_t other{ kept == b ? a : b };
				_kept = kept;

				// 消える三角形(a と b の両方を持つ)。
				for (const uint32_t t0 : _positions[other].tris)
				{
					Triangle& tri{ _triangles[t0] };
					if (!tri.alive)
					{
						continue;
					}
					bool hasA{ false }, hasB{ false };
					for (const uint32_t w : tri.w)
					{
						const uint32_t pos{ _wedges[Root(w)].pos };
						hasA |= pos == a;
						hasB |= pos == b;
					}
					if (hasA && hasB)
					{
						tri.alive = false;
						--_aliveTriangles;
					}
				}
				// ウェッジの併合(組ごとに代表 1 つ。固定した頂点があればそれが代表)。
				for (const CollapsePlan::Group& g : plan.groups)
				{
					uint32_t rep{ g.fixed ? g.fixedWedge : g.wedges[0] };
					if (!g.fixed)
					{
						for (const uint32_t w : g.wedges)
						{
							if (_wedges[w].pos == kept)
							{
								rep = w;
								break;
							}
						}
					}
					Quadric sum{};
					for (const uint32_t w : g.wedges)
					{
						sum.Add(_wedges[w].q, _n);
					}
					Wedge& wedge{ _wedges[rep] };
					wedge.q = sum;
					if (!g.fixed)
					{
						bool changed{ false };
						for (uint32_t d = 0; d < _m; ++d)
						{
							changed |= wedge.attr[d] != g.attr[d];
							wedge.attr[d] = g.attr[d];
						}
						for (uint32_t i = 0; i < _rawCount; ++i)
						{
							changed |= wedge.raw[i] != g.raw[i];
							wedge.raw[i] = g.raw[i];
						}
						wedge.modified |= changed;
					}
					for (const uint32_t w : g.wedges)
					{
						if (w != rep)
						{
							_wedges[w].remap = rep;
						}
					}
					if (wedge.pos != kept)
					{
						wedge.pos = kept;
						wedge.modified = true; // 位置が変わる(出力は新頂点)
						_positions[kept].wedges.push_back(rep);
					}
				}
				// 位置の更新と三角形の付け替え。
				Position& keptPos{ _positions[kept] };
				Position& otherPos{ _positions[other] };
				if (keptPos.p != plan.p)
				{
					keptPos.p = plan.p;
					for (const uint32_t w : keptPos.wedges)
					{
						if (_wedges[w].remap == w)
						{
							_wedges[w].modified = true;
						}
					}
				}
				keptPos.pq.Add(otherPos.pq);
				keptPos.drift = plan.drift;
				keptPos.locked = keptPos.locked || otherPos.locked;
				keptPos.border = keptPos.border || otherPos.border;
				for (const uint32_t t0 : otherPos.tris)
				{
					if (_triangles[t0].alive)
					{
						keptPos.tris.push_back(t0);
					}
				}
				otherPos.alive = false;
				otherPos.tris.clear();
				otherPos.wedges.clear();
				++keptPos.version;
				keptPos.wedges.erase(std::remove_if(keptPos.wedges.begin(), keptPos.wedges.end(),
					[&](const uint32_t w) { return _wedges[w].remap != w; }), keptPos.wedges.end());
				keptPos.tris.erase(std::remove_if(keptPos.tris.begin(), keptPos.tris.end(),
					[&](const uint32_t t0) { return !_triangles[t0].alive; }), keptPos.tris.end());
			}

			[[nodiscard]] uint32_t AppendVertex(const uint32_t w, std::vector<uint32_t>& canonicalOfPos)
			{
				const Wedge& wedge{ _wedges[w] };
				StaticMeshVertex vertex{ _mesh.vertices[wedge.global] };
				const Position& position{ _positions[wedge.pos] };
				vertex.position[0] = static_cast<float>(position.p[0]);
				vertex.position[1] = static_cast<float>(position.p[1]);
				vertex.position[2] = static_cast<float>(position.p[2]);
				// 法線は正規化(0 なら元のまま)、接線は新しい法線に直交化。
				float nx{ wedge.raw[0] }, ny{ wedge.raw[1] }, nz{ wedge.raw[2] };
				const float nl{ std::sqrt(nx * nx + ny * ny + nz * nz) };
				if (nl > 1e-6f)
				{
					nx /= nl;
					ny /= nl;
					nz /= nl;
					vertex.normal[0] = nx;
					vertex.normal[1] = ny;
					vertex.normal[2] = nz;
					const float dot{ vertex.tangent[0] * nx + vertex.tangent[1] * ny + vertex.tangent[2] * nz };
					const float tx{ vertex.tangent[0] - dot * nx }, ty{ vertex.tangent[1] - dot * ny }, tz{ vertex.tangent[2] - dot * nz };
					const float tl{ std::sqrt(tx * tx + ty * ty + tz * tz) };
					if (tl > 1e-6f)
					{
						vertex.tangent[0] = tx / tl;
						vertex.tangent[1] = ty / tl;
						vertex.tangent[2] = tz / tl;
					}
				}
				vertex.uv[0] = wedge.raw[3];
				vertex.uv[1] = wedge.raw[4];
				const uint32_t index{ static_cast<uint32_t>(_mesh.vertices.size()) };
				_mesh.vertices.push_back(vertex);
				if (!_mesh.vertexAttributes.empty())
				{
					StaticMeshVertexAttributes attributes{ wedge.global < _mesh.vertexAttributes.size()
						? _mesh.vertexAttributes[wedge.global] : StaticMeshVertexAttributes{} };
					uint32_t k{ 5 };
					if ((_mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0)
					{
						for (uint32_t c = 0; c < 4; ++c)
						{
							attributes.color0[c] = static_cast<uint8_t>(std::clamp(std::lround(wedge.raw[k++] * 255.0f), 0l, 255l));
						}
					}
					if ((_mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0)
					{
						attributes.uv1[0] = wedge.raw[k++];
						attributes.uv1[1] = wedge.raw[k++];
					}
					_mesh.vertexAttributes.push_back(attributes);
				}
				if (canonicalOfPos[wedge.pos] == UINT32_MAX)
				{
					canonicalOfPos[wedge.pos] = index;
				}
				_positionRemap.push_back(canonicalOfPos[wedge.pos]);
				++_appended;
				return index;
			}

			RenderMeshData& _mesh;
			std::vector<uint32_t>& _positionRemap;
			const std::vector<float>& _weights;
			std::vector<uint32_t> _attrDims{};
			uint32_t _rawCount{ 0 };
			uint32_t _m{ 0 };
			uint32_t _n{ 3 };
			std::vector<Wedge> _wedges{};
			std::vector<Position> _positions{};
			std::vector<Triangle> _triangles{};
			std::vector<std::pair<uint32_t, uint32_t>> _borderEdges{}; // 入力の開いた縁(min, max)。昇順
			size_t _aliveTriangles{ 0 };
			std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> _heap{};
			double _maxError2{ 0.0 };
			double _maxInputEdge{ 0.0 };
			double _maxDrift{ 0.0 };
			uint32_t _kept{ 0 };
			uint32_t _appended{ 0 };
		};
	}

	QuadricSimplifyResult SimplifyQuadric(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices, const std::vector<float>& weights,
		const size_t targetIndexCount)
	{
		Simplifier simplifier{ mesh, positionRemap, lock, indices, weights };
		simplifier.Run(targetIndexCount);
		return simplifier.Emit();
	}

	std::vector<uint32_t> SimplifyQuadricIndices(RenderMeshData& mesh, std::vector<uint32_t>& positionRemap,
		const std::vector<unsigned char>& lock, const std::vector<uint32_t>& indices, const std::vector<float>& weights,
		const size_t targetIndexCount, float* const outError)
	{
		QuadricSimplifyResult result{ SimplifyQuadric(mesh, positionRemap, lock, indices, weights, targetIndexCount) };
		if (outError != nullptr)
		{
			*outError = result.error;
		}
		return std::move(result.indices);
	}
}
