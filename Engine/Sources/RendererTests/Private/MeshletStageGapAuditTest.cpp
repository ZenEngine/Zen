#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END
#include <gtest/gtest.h>

#include <cinttypes>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// 簡約の品質の改善が、どの段階で LOD の削減(粗い段の選択)につながらなくなっているかの診断表(MeshletCookQuality.md §26。合否なし・opt-in)。
// グループごと(= DAG の 1 段の簡約 1 回)に次の 4 列を並べて標準出力へ書く(`[a26g]` 行。集計は scratchpad の Python):
//   1. 実測した見た目の差: グループの出力(生成クラスタ)と、それが置き換える子(メンバー)の切り口との差、および LOD0(グループが覆う範囲だけ)との差。
//      長さ = 両方向の面積一様な標本の最近点距離(P99 / 最大)、法線 = 標本点と最近点の補間法線(描く法線)の角度(平均 / P95)。
//   2. 簡約器の返り値(段のローカル誤差 = groupError − 子の最大。Hoppe は「段の誤差を形だけにした build」= +Lhs を別に回して形の項を取る)。
//   3. 累積後の保存誤差(groupError = 子の最大 + 段の誤差。Zen の単調性の補正はこの max だけ)。
//   4. 切り替わる距離(LOD 球と groupError から、T = 0.8 px・1080p・縦 58.7155°で親へ切り替わる中心からの距離)と、実測の差(LOD0 との P99)を
//      同じ T で画素に換算したときに許される距離(出力の頂点を包む球の半径 + 差 × lodScale ÷ T)。
// グループが覆う LOD0 の範囲は BuildMeshlets(§24)と同じ分け方(PartitionSourceTriangles = 元の三角形を重心の最近の生成クラスタへ)を
// テスト側で dagGroups の順に再現する(V3 の cook は範囲を追わないので)。
// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletStageGapAudit.*
namespace zen
{
	// MeshCook/Private/AttributeResolve.h(MeshCook は全構成で静的ライブラリ)。
	std::vector<std::vector<uint32_t>> PartitionSourceTriangles(const RenderMeshData& mesh,
		const std::vector<uint32_t>& sourceTriangles, const std::vector<const std::vector<uint32_t>*>& targets);
}

namespace zen::test
{
	// MeshletHoppeSimplifyAuditTest.cpp の関数(同じ exe)。
	namespace hoppe_audit
	{
		std::map<std::string, std::filesystem::path> SourceAssets(const std::filesystem::path& cookedDir);
		bool LoadCookInput(const std::filesystem::path& source, RenderMeshData& mesh);
		HoppeSimplifySettings ParseHoppeVariant(const std::string& name);
	}

	namespace stage_gap
	{
		struct D3 final
		{
			double x, y, z;
		};
		[[nodiscard]] D3 Sub(const D3& a, const D3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		[[nodiscard]] D3 Add(const D3& a, const D3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		[[nodiscard]] D3 Mul(const D3& a, const double s) { return { a.x * s, a.y * s, a.z * s }; }
		[[nodiscard]] double Dot(const D3& a, const D3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		[[nodiscard]] D3 Cross(const D3& a, const D3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		[[nodiscard]] double Length(const D3& a) { return std::sqrt(Dot(a, a)); }
		[[nodiscard]] D3 NormalizedOrZero(const D3& a)
		{
			const double l{ Length(a) };
			return l > 1.0e-20 ? Mul(a, 1.0 / l) : D3{ 0.0, 0.0, 0.0 };
		}
		[[nodiscard]] D3 PositionOf(const RenderMeshData& mesh, const uint32_t v)
		{
			const float* const p{ mesh.vertices[v].position };
			return { p[0], p[1], p[2] };
		}
		[[nodiscard]] D3 NormalOf(const RenderMeshData& mesh, const uint32_t v)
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
		[[nodiscard]] Closest ClosestOnTriangle(const D3& p, const D3& a, const D3& b, const D3& c)
		{
			const D3 ab{ Sub(b, a) }, ac{ Sub(c, a) }, ap{ Sub(p, a) };
			const auto make = [&](const double v, const double w)
			{
				const D3 q{ Add(a, Add(Mul(ab, v), Mul(ac, w))) };
				const D3 d{ Sub(p, q) };
				return Closest{ Dot(d, d), 1.0 - v - w, v, w };
			};
			const double d1{ Dot(ab, ap) }, d2{ Dot(ac, ap) };
			if (d1 <= 0.0 && d2 <= 0.0)
			{
				return make(0.0, 0.0);
			}
			const D3 bp{ Sub(p, b) };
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
			const D3 cp{ Sub(p, c) };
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

		// 三角形列(mesh.vertices の index の 3 つ組)の AABB の木。葉 ≤ 4 枚、重心の広がりの最長軸の中央値で二分。最近点を返す。
		class TriangleBvh final
		{
		public:
			struct Hit final
			{
				uint32_t triangle{ UINT32_MAX };
				Closest closest{};
			};

			TriangleBvh(const RenderMeshData& mesh, const std::vector<uint32_t>& indices) : _mesh{ mesh }, _indices{ indices }
			{
				const uint32_t triangles{ static_cast<uint32_t>(indices.size() / 3) };
				_order.resize(triangles);
				std::vector<D3> centroids(triangles);
				for (uint32_t t = 0; t < triangles; ++t)
				{
					_order[t] = t;
					centroids[t] = Mul(Add(Add(Vertex(t, 0), Vertex(t, 1)), Vertex(t, 2)), 1.0 / 3.0);
				}
				if (triangles == 0)
				{
					return;
				}
				struct Task final
				{
					uint32_t node, first, count;
				};
				_nodes.push_back({});
				std::vector<Task> stack{ { 0u, 0u, triangles } };
				while (!stack.empty())
				{
					const Task task{ stack.back() };
					stack.pop_back();
					Node node{};
					D3 clo{ DBL_MAX, DBL_MAX, DBL_MAX }, chi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
					for (uint32_t i = task.first; i < task.first + task.count; ++i)
					{
						const uint32_t t{ _order[i] };
						for (uint32_t k = 0; k < 3; ++k)
						{
							const D3 p{ Vertex(t, k) };
							node.lo = { std::min(node.lo.x, p.x), std::min(node.lo.y, p.y), std::min(node.lo.z, p.z) };
							node.hi = { std::max(node.hi.x, p.x), std::max(node.hi.y, p.y), std::max(node.hi.z, p.z) };
						}
						const D3& c{ centroids[t] };
						clo = { std::min(clo.x, c.x), std::min(clo.y, c.y), std::min(clo.z, c.z) };
						chi = { std::max(chi.x, c.x), std::max(chi.y, c.y), std::max(chi.z, c.z) };
					}
					if (task.count <= 4)
					{
						node.first = task.first;
						node.count = task.count;
						_nodes[task.node] = node;
						continue;
					}
					const D3 extent{ Sub(chi, clo) };
					const uint32_t axis{ extent.x >= extent.y && extent.x >= extent.z ? 0u : (extent.y >= extent.z ? 1u : 2u) };
					const auto key = [&](const uint32_t t) { return axis == 0 ? centroids[t].x : (axis == 1 ? centroids[t].y : centroids[t].z); };
					const uint32_t half{ task.count / 2 };
					std::nth_element(_order.begin() + task.first, _order.begin() + task.first + half, _order.begin() + task.first + task.count,
						[&](const uint32_t a, const uint32_t b) { return key(a) < key(b) || (key(a) == key(b) && a < b); });
					node.left = static_cast<uint32_t>(_nodes.size());
					node.count = 0;
					_nodes[task.node] = node;
					_nodes.push_back({});
					_nodes.push_back({});
					stack.push_back({ node.left, task.first, half });
					stack.push_back({ node.left + 1, task.first + half, task.count - half });
				}
			}

			[[nodiscard]] Hit Nearest(const D3& p) const
			{
				Hit best{};
				if (_nodes.empty())
				{
					return best;
				}
				std::vector<uint32_t> stack{ 0u };
				while (!stack.empty())
				{
					const Node& node{ _nodes[stack.back()] };
					stack.pop_back();
					if (BoxDistanceSq(node, p) >= best.closest.distanceSq)
					{
						continue;
					}
					if (node.count > 0)
					{
						for (uint32_t i = node.first; i < node.first + node.count; ++i)
						{
							const uint32_t t{ _order[i] };
							const Closest c{ ClosestOnTriangle(p, Vertex(t, 0), Vertex(t, 1), Vertex(t, 2)) };
							if (c.distanceSq < best.closest.distanceSq)
							{
								best.triangle = t;
								best.closest = c;
							}
						}
						continue;
					}
					const double dl{ BoxDistanceSq(_nodes[node.left], p) }, dr{ BoxDistanceSq(_nodes[node.left + 1], p) };
					// 近い方を後に積む(先に取り出す)。
					if (dl < dr)
					{
						stack.push_back(node.left + 1);
						stack.push_back(node.left);
					}
					else
					{
						stack.push_back(node.left);
						stack.push_back(node.left + 1);
					}
				}
				return best;
			}

			[[nodiscard]] D3 NormalAt(const Hit& hit) const
			{
				const uint32_t t{ hit.triangle };
				return NormalizedOrZero(Add(Add(Mul(NormalOf(_mesh, _indices[t * 3]), hit.closest.u), Mul(NormalOf(_mesh, _indices[t * 3 + 1]), hit.closest.v)),
					Mul(NormalOf(_mesh, _indices[t * 3 + 2]), hit.closest.w)));
			}

		private:
			struct Node final
			{
				D3 lo{ DBL_MAX, DBL_MAX, DBL_MAX };
				D3 hi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
				uint32_t left{ 0 };
				uint32_t first{ 0 };
				uint32_t count{ 0 };
			};
			[[nodiscard]] D3 Vertex(const uint32_t t, const uint32_t k) const { return PositionOf(_mesh, _indices[t * 3 + k]); }
			[[nodiscard]] static double BoxDistanceSq(const Node& node, const D3& p)
			{
				const double dx{ std::max({ node.lo.x - p.x, 0.0, p.x - node.hi.x }) };
				const double dy{ std::max({ node.lo.y - p.y, 0.0, p.y - node.hi.y }) };
				const double dz{ std::max({ node.lo.z - p.z, 0.0, p.z - node.hi.z }) };
				return dx * dx + dy * dy + dz * dz;
			}
			const RenderMeshData& _mesh;
			const std::vector<uint32_t>& _indices;
			std::vector<uint32_t> _order{};
			std::vector<Node> _nodes{};
		};

		// 標本点(位置と補間した法線)。area = 面積一様な標本(分位・平均に使う)、それ以外 = 頂点・辺の中点(最大だけに使う)。
		struct Sample final
		{
			D3 p;
			D3 n;
			bool area;
		};
		// 面積一様な標本を約 target 個(三角形ごとに面積比で誤差拡散して配る。三角形内は R2 列)+ 頂点・辺の中点。決定的。
		[[nodiscard]] std::vector<Sample> SampleSurface(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const size_t target)
		{
			std::vector<Sample> out{};
			const size_t triangles{ indices.size() / 3 };
			std::vector<double> areas(triangles);
			double total{ 0.0 };
			for (size_t t = 0; t < triangles; ++t)
			{
				const D3 a{ PositionOf(mesh, indices[t * 3]) }, b{ PositionOf(mesh, indices[t * 3 + 1]) }, c{ PositionOf(mesh, indices[t * 3 + 2]) };
				areas[t] = 0.5 * Length(Cross(Sub(b, a), Sub(c, a)));
				total += areas[t];
			}
			constexpr double kG{ 1.32471795724474602596 };
			const double a1{ 1.0 / kG }, a2{ 1.0 / (kG * kG) };
			uint64_t sequence{ 0 };
			double accumulated{ 0.0 };
			uint64_t emitted{ 0 };
			for (size_t t = 0; t < triangles; ++t)
			{
				const uint32_t ia{ indices[t * 3] }, ib{ indices[t * 3 + 1] }, ic{ indices[t * 3 + 2] };
				const D3 a{ PositionOf(mesh, ia) }, b{ PositionOf(mesh, ib) }, c{ PositionOf(mesh, ic) };
				const D3 na{ NormalOf(mesh, ia) }, nb{ NormalOf(mesh, ib) }, nc{ NormalOf(mesh, ic) };
				const auto at = [&](const double u, const double v, const bool area)
				{
					const double w{ 1.0 - u - v };
					out.push_back({ Add(Add(Mul(a, w), Mul(b, u)), Mul(c, v)), NormalizedOrZero(Add(Add(Mul(na, w), Mul(nb, u)), Mul(nc, v))), area });
				};
				at(0.0, 0.0, false);
				at(1.0, 0.0, false);
				at(0.0, 1.0, false);
				at(0.5, 0.0, false);
				at(0.0, 0.5, false);
				at(0.5, 0.5, false);
				if (total <= 0.0)
				{
					continue;
				}
				accumulated += areas[t] / total * static_cast<double>(target);
				const uint64_t until{ static_cast<uint64_t>(std::floor(accumulated)) };
				for (; emitted < until; ++emitted)
				{
					double u{ std::fmod(0.5 + a1 * static_cast<double>(sequence), 1.0) };
					double v{ std::fmod(0.5 + a2 * static_cast<double>(sequence), 1.0) };
					++sequence;
					if (u + v > 1.0)
					{
						u = 1.0 - u;
						v = 1.0 - v;
					}
					at(u, v, true);
				}
			}
			return out;
		}

		[[nodiscard]] double Quantile(std::vector<double> values, const double q)
		{
			if (values.empty())
			{
				return 0.0;
			}
			const size_t at{ std::min(values.size() - 1, static_cast<size_t>(q * static_cast<double>(values.size() - 1) + 0.5)) };
			std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(at), values.end());
			return values[at];
		}

		// 2 つの面の差: 両方向の標本の最近点距離(P99 = 方向ごとの P99 の大きい方、最大)と、法線の角度(度。両方向の面積標本を合わせた平均・P95)。
		struct SurfaceDiff final
		{
			double p99{ 0.0 };
			double max{ 0.0 };
			double normalMean{ 0.0 };
			double normalP95{ 0.0 };
		};
		[[nodiscard]] SurfaceDiff CompareSurfaces(const RenderMeshData& mesh, const std::vector<uint32_t>& a, const std::vector<uint32_t>& b, const size_t samples)
		{
			SurfaceDiff out{};
			if (a.empty() || b.empty())
			{
				return out;
			}
			std::vector<double> angles{};
			const auto oneWay = [&](const std::vector<uint32_t>& from, const std::vector<uint32_t>& to)
			{
				const TriangleBvh bvh{ mesh, to };
				std::vector<double> distances{};
				for (const Sample& s : SampleSurface(mesh, from, samples))
				{
					const TriangleBvh::Hit hit{ bvh.Nearest(s.p) };
					if (hit.triangle == UINT32_MAX)
					{
						continue;
					}
					const double d{ std::sqrt(hit.closest.distanceSq) };
					out.max = std::max(out.max, d);
					if (s.area)
					{
						distances.push_back(d);
						const double cosine{ std::clamp(Dot(s.n, bvh.NormalAt(hit)), -1.0, 1.0) };
						angles.push_back(static_cast<double>(Math::RadiansToDegrees(static_cast<float>(std::acos(cosine)))));
					}
				}
				out.p99 = std::max(out.p99, Quantile(std::move(distances), 0.99));
			};
			oneWay(a, b);
			oneWay(b, a);
			double sum{ 0.0 };
			for (const double angle : angles)
			{
				sum += angle;
			}
			out.normalMean = angles.empty() ? 0.0 : sum / static_cast<double>(angles.size());
			out.normalP95 = Quantile(std::move(angles), 0.95);
			return out;
		}

		[[nodiscard]] uint32_t TriangleCountOf(const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFFu; }
		void AppendMeshletTriangles(const RenderMeshData& mesh, const uint32_t m, std::vector<uint32_t>& out)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			for (uint32_t t = 0; t < TriangleCountOf(meshlet); ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				for (uint32_t k = 0; k < 3; ++k)
				{
					out.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
				}
			}
		}
		[[nodiscard]] double MeanEdgeOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			double sum{ 0.0 };
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					sum += Length(Sub(PositionOf(mesh, indices[t + k]), PositionOf(mesh, indices[t + (k + 1) % 3])));
				}
			}
			return indices.size() >= 3 ? sum / static_cast<double>(indices.size()) : 0.0;
		}
		// 三角形列の頂点を包む球の半径(meshopt_computeSphereBounds)。
		[[nodiscard]] double GeometryRadiusOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			std::vector<float> points{};
			points.reserve(indices.size() * 3);
			for (const uint32_t v : indices)
			{
				points.insert(points.end(), { mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2] });
			}
			if (points.empty())
			{
				return 0.0;
			}
			return meshopt_computeSphereBounds(points.data(), indices.size(), 3 * sizeof(float), nullptr, 0).radius;
		}

		// 変種: "V3" = 既定(meshoptimizer)、"H..." = simplifier = Hoppe(ParseHoppeVariant)。修飾 "+G<n>" = グループの目標クラスタ数、
		// "+Cs<n>" = 小部品の多いグループだけ持ち越す(§23)、"+Lhs" = 段の誤差を Hoppe の形の誤差だけにする(§20)。
		[[nodiscard]] bool ApplyVariant(const std::string& fullVariant, MeshletBuildOptions& options)
		{
			std::istringstream modifiers{ fullVariant };
			std::string base{}, modifier{};
			std::getline(modifiers, base, '+');
			while (std::getline(modifiers, modifier, '+'))
			{
				if (modifier.size() > 1 && modifier[0] == 'G')
				{
					options.groupTargetClusters = static_cast<uint32_t>(std::stoul(modifier.substr(1)));
				}
				else if (modifier.size() > 2 && modifier[0] == 'C' && modifier[1] == 's')
				{
					options.hoppeCarrySmallPartsMeanTriangles = std::stof(modifier.substr(2));
				}
				else if (modifier == "Lhs")
				{
					options.lodErrorSource = MeshletLodErrorSource::HoppeShape;
				}
				else if (modifier == "Lz")
				{
					// §24: 段の誤差を LOD0 に対して測り直す(Lod0Sampled)。Zq<分位>・Zn<法線の項の係数>。
					options.lodErrorSource = MeshletLodErrorSource::Lod0Sampled;
				}
				else if (modifier.size() > 2 && modifier[0] == 'Z' && modifier[1] == 'q')
				{
					options.lodErrorLod0Quantile = std::stof(modifier.substr(2));
				}
				else if (modifier.size() > 2 && modifier[0] == 'Z' && modifier[1] == 'n')
				{
					options.lodErrorLod0NormalScale = std::stof(modifier.substr(2));
				}
				else
				{
					return false;
				}
			}
			if (!base.empty() && base[0] == 'H')
			{
				options.simplifier = MeshletSimplifier::Hoppe;
				options.hoppe = hoppe_audit::ParseHoppeVariant(base);
				return true;
			}
			return base == "V3";
		}

		// グループの段の誤差(groupError − 子の lodError の最大)。
		[[nodiscard]] std::vector<double> StepErrorsOf(const RenderMeshData& mesh)
		{
			std::vector<double> out{};
			out.reserve(mesh.dagGroups.size());
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				float maxChild{ 0.0f };
				for (const uint32_t m : group.members)
				{
					maxChild = std::max(maxChild, mesh.meshletCullInfo[m].lodError);
				}
				out.push_back(static_cast<double>(group.error) - static_cast<double>(maxChild));
			}
			return out;
		}

		// 三角形列を OBJ(位置・UV0・法線)に書く。
		void WriteObjWithUv(const std::filesystem::path& path, const RenderMeshData& mesh, const std::vector<uint32_t>& cut)
		{
			std::vector<uint32_t> unique{ cut };
			std::sort(unique.begin(), unique.end());
			unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
			std::ofstream file{ path, std::ios::binary };
			if (!file)
			{
				ADD_FAILURE() << "書けない: " << path.string();
				return;
			}
			char line[256]{};
			for (const uint32_t v : unique)
			{
				const StaticMeshVertex& x{ mesh.vertices[v] };
				std::snprintf(line, sizeof(line), "v %.9g %.9g %.9g\nvt %.9g %.9g\nvn %.9g %.9g %.9g\n", x.position[0], x.position[1], x.position[2],
					x.uv[0], x.uv[1], x.normal[0], x.normal[1], x.normal[2]);
				file << line;
			}
			for (size_t t = 0; t + 2 < cut.size(); t += 3)
			{
				file << "f";
				for (uint32_t k = 0; k < 3; ++k)
				{
					const size_t local{ static_cast<size_t>(std::lower_bound(unique.begin(), unique.end(), cut[t + k]) - unique.begin()) + 1 };
					file << " " << local << "/" << local << "/" << local;
				}
				file << "\n";
			}
		}

		// 点群の包む球(中心・半径)。
		[[nodiscard]] meshopt_Bounds SphereOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			std::vector<float> points{};
			points.reserve(indices.size() * 3);
			for (const uint32_t v : indices)
			{
				points.insert(points.end(), { mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2] });
			}
			if (points.empty())
			{
				return meshopt_Bounds{};
			}
			return meshopt_computeSphereBounds(points.data(), indices.size(), 3 * sizeof(float), nullptr, 0);
		}
		// 2 回の build が同じ DAG(グループごとの生成クラスタの三角形数)か。
		[[nodiscard]] std::vector<uint32_t> DagSignatureOf(const RenderMeshData& mesh)
		{
			std::vector<uint32_t> out{};
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				out.push_back(group.level);
				out.push_back(static_cast<uint32_t>(group.members.size()));
				for (const uint32_t m : group.generated)
				{
					out.push_back(TriangleCountOf(mesh.meshlets[m]));
				}
			}
			return out;
		}
	}

	TEST(MeshletStageGapAudit, DISABLED_GroupStageTable)
	{
		using namespace stage_gap;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		// §21 の 7 資産(GUID・名前)。
		const std::pair<const char*, const char*> assets[]{
			{ "35ca7b3019774b498af776f6287ac63b", "LampStreet" },
			{ "5dec733b18a0984ab7ad307411a5a064", "Chair" },
			{ "c87e0097b340e541ae0e1a889930ea21", "Fence" },
			{ "fe47bad80236754b9718e10bad43201c", "Gondola" },
			{ "2555a79a2e014344a7a530993ecfd8e2", "Ground" },
			{ "36b9ae09850d84498f3efb732fed6667", "Proxy0202" },
			{ "2598ef508250514f91b7fb4e2a681fb9", "FlowerPot02" },
		};
		// V3 = 既定、V3+G16 = グループの大きさだけ §23 に合わせた既定、H_p1_q2+G16+Cs32 = §23 の組み合わせ(e)。
		const char* const variants[]{ "V3", "V3+G16", "H_p1_q2+G16+Cs32" };
		// c01 の主ビュー: 1080p・縦 58.7155°・T = 0.8 px(インスタンスの拡大は 1 とみなす)。
		constexpr double kThresholdPx{ 0.8 };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::printf("[a26h] asset,variant,group,level,members,generated,childTris,outTris,lod0Tris,outMeanEdge,lod0MeanEdge,"
					"childP99,childMax,childNMean,childN95,lod0P99,lod0Max,lod0NMean,lod0N95,step,stepShape,maxChild,groupError,lodRadius,geoRadius,"
					"dSwitch,dAllowedP99,dAllowedMax\n");
		for (const auto& [guid, name] : assets)
		{
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			for (const char* const variant : variants)
			{
				const std::string fullVariant{ variant };
				const bool hoppe{ fullVariant[0] == 'H' };
				// Hoppe は段の誤差を形だけにした build を先に回して形の項を取る(簡約の結果は同じ = DAG の署名で確かめる)。
				std::vector<double> shapeSteps{};
				std::vector<uint32_t> shapeSignature{};
				if (hoppe)
				{
					RenderMeshData shapeMesh{};
					ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, shapeMesh));
					MeshletBuildOptions shapeOptions{};
					ASSERT_TRUE(ApplyVariant(fullVariant + "+Lhs", shapeOptions));
					BuildMeshlets(shapeMesh, shapeOptions);
					shapeSteps = StepErrorsOf(shapeMesh);
					shapeSignature = DagSignatureOf(shapeMesh);
				}
				RenderMeshData mesh{};
				ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, mesh));
				MeshletBuildDiagnostics diagnostics{};
				MeshletBuildOptions options{};
				options.diagnostics = &diagnostics;
				ASSERT_TRUE(ApplyVariant(fullVariant, options)) << fullVariant;
				BuildMeshlets(mesh, options);
				const std::vector<double> steps{ StepErrorsOf(mesh) };
				const bool shapeMatches{ hoppe && shapeSignature == DagSignatureOf(mesh) };
				if (hoppe && !shapeMatches)
				{
					std::printf("[a26warn] %s %s: +Lhs の DAG が違う(形の項は出さない)\n", name, variant);
				}
				for (size_t level = 1; level < diagnostics.levels.size(); ++level)
				{
					const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[level] };
					std::printf("[a26lvl] %s,%s,%zu,groups %llu progressed %llu | step from simplify %llu sloppy %llu edgeCapped %llu prune %llu discontinuity %llu other %llu"
								" | locked group border %llu / %llu positions\n",
						name, variant, level, d.groups, d.groupsProgressed, d.stepErrorFromSimplify, d.stepErrorFromSloppy, d.stepErrorEdgeCapped, d.stepErrorFromPrune,
						d.stepErrorFromDiscontinuity, d.stepErrorOther, d.lockedGroupBorder, d.uniquePositions);
				}
				// LOD0 の範囲(クラスタごと)。LOD0 のクラスタは自分の三角形、生成クラスタは dagGroups の順にグループの範囲を分けて決める。
				const uint32_t lod0Count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
				std::vector<std::shared_ptr<const std::vector<uint32_t>>> rangeOf(mesh.meshlets.size());
				for (uint32_t m = 0; m < lod0Count; ++m)
				{
					std::vector<uint32_t> own{};
					AppendMeshletTriangles(mesh, m, own);
					rangeOf[m] = std::make_shared<const std::vector<uint32_t>>(std::move(own));
				}
				for (size_t g = 0; g < mesh.dagGroups.size(); ++g)
				{
					const MeshletDagGroup& group{ mesh.dagGroups[g] };
					std::vector<uint32_t> children{}, output{}, lod0{};
					float maxChild{ 0.0f };
					bool rangeKnown{ true };
					for (const uint32_t m : group.members)
					{
						AppendMeshletTriangles(mesh, m, children);
						maxChild = std::max(maxChild, mesh.meshletCullInfo[m].lodError);
						if (rangeOf[m] == nullptr)
						{
							rangeKnown = false;
							continue;
						}
						lod0.insert(lod0.end(), rangeOf[m]->begin(), rangeOf[m]->end());
					}
					std::vector<std::vector<uint32_t>> generatedTriangles(group.generated.size());
					std::vector<const std::vector<uint32_t>*> targets{};
					for (size_t k = 0; k < group.generated.size(); ++k)
					{
						AppendMeshletTriangles(mesh, group.generated[k], generatedTriangles[k]);
						output.insert(output.end(), generatedTriangles[k].begin(), generatedTriangles[k].end());
						targets.push_back(&generatedTriangles[k]);
					}
					if (rangeKnown)
					{
						std::vector<std::vector<uint32_t>> parts{ PartitionSourceTriangles(mesh, lod0, targets) };
						for (size_t k = 0; k < group.generated.size(); ++k)
						{
							rangeOf[group.generated[k]] = std::make_shared<const std::vector<uint32_t>>(std::move(parts[k]));
						}
					}
					else
					{
						std::printf("[a26warn] %s %s group %zu: メンバーの LOD0 の範囲が未決定\n", name, variant, g);
					}
					// 標本数: 出力の三角形数の 8 倍(512〜8192)。両面に同じ数。
					const size_t sampleCount{ std::clamp<size_t>(output.size() / 3 * 8, 512, 8192) };
					const SurfaceDiff childDiff{ CompareSurfaces(mesh, output, children, sampleCount) };
					const SurfaceDiff lod0Diff{ rangeKnown ? CompareSurfaces(mesh, output, lod0, sampleCount) : SurfaceDiff{} };
					const double geoRadius{ GeometryRadiusOf(mesh, output) };
					const double groupError{ static_cast<double>(group.error) };
					const double dSwitch{ static_cast<double>(group.radius) + groupError * lodScale / kThresholdPx };
					const double dAllowedP99{ geoRadius + lod0Diff.p99 * lodScale / kThresholdPx };
					const double dAllowedMax{ geoRadius + lod0Diff.max * lodScale / kThresholdPx };
					std::printf("[a26g] %s,%s,%zu,%u,%zu,%zu,%zu,%zu,%zu,%.6g,%.6g,%.6g,%.6g,%.4g,%.4g,%.6g,%.6g,%.4g,%.4g,%.6g,%s,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g\n",
						name, variant, g, group.level + 1u, group.members.size(), group.generated.size(), children.size() / 3, output.size() / 3, lod0.size() / 3,
						MeanEdgeOf(mesh, output), MeanEdgeOf(mesh, lod0), childDiff.p99, childDiff.max, childDiff.normalMean, childDiff.normalP95, lod0Diff.p99,
						lod0Diff.max, lod0Diff.normalMean, lod0Diff.normalP95, steps[g],
						shapeMatches ? std::to_string(shapeSteps[g]).c_str() : "", static_cast<double>(maxChild), groupError, static_cast<double>(group.radius),
						geoRadius, dSwitch, dAllowedP99, dAllowedMax);
				}
				std::fflush(stdout);
			}
		}
	}

	// 画面の負担が大きい 5 資産の 3 段の判定(MeshletCookQuality.md §26):
	//   (1) 存在: c01 の代表距離で UE と同じ三角形数まで DAG を落とした切り口(T の二分探索)を OBJ(位置・UV0・法線)で
	//       Samples/Sandbox/Saved/a26cut_<名前>_<変種>_<三角形>.obj に書く(比較は scratchpad の Python。元 = UE のソースモデル)。LOD0 も a26cut_<名前>_L0.obj。
	//   (2) 選択: T = 0.8 の切り口で、親へ切り替わらなかったグループ(メンバーが切り口に居る = 親の投影誤差 > T)ごとに、保存誤差・子の最大・
	//       LOD 球・投影誤差と、実測の差(LOD0 との P99)を同じ距離で投影した値を `[a26b]` 行に並べる。
	//   (3) 費用: T = 0.8 と目標の切り口の三角形・クラスタ・三角形 / クラスタ・段の内訳(`[a26c]` 行)。
	TEST(MeshletStageGapAudit, DISABLED_HeavyAssetsThreeStages)
	{
		using namespace stage_gap;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		struct HeavyAsset final
		{
			const char* guid;
			const char* name;
			double distance;               // c01 で最も多く描いたインスタンスの距離 ÷ スケール(§17.3 の D)
			std::vector<uint64_t> targets; // UE の書き出しの三角形数(と c01 の UE の数)
		};
		const HeavyAsset assets[]{
			{ "2598ef508250514f91b7fb4e2a681fb9", "FlowerPot02", 16.0, { 10909, 9404 } },
			{ "36b9ae09850d84498f3efb732fed6667", "Proxy0202", 73.0, { 20782 } },
			{ "86562c1e5b7d734e9fb44cd93193c2f5", "Proxy0201", 72.0, { 14111 } },
			{ "fe47bad80236754b9718e10bad43201c", "Gondola", 17.0, { 41070, 30345 } },
			{ "180b7f4c1b730d4a8262b04b0e082bbb", "FlowerPot04", 10.0, { 504 } },
		};
		const char* const variants[]{ "V3", "H_p1_q2+G16+Cs32", "V3+Lz+Zn0.5" };
		constexpr double kThresholdPx{ 0.8 };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::printf("[a26bh] asset,variant,group,level,blocking,members,outTris,lod0Tris,childP99,lod0P99,lod0Max,lod0NMean,lod0N95,step,stepShape,maxChild,"
					"groupError,lodRadius,geoRadius,pxLod,pxGeo,pxMeasP99,pxMeasMax,pxChild,pxStep\n");
		for (const HeavyAsset& asset : assets)
		{
			const auto source{ sources.find(asset.guid) };
			ASSERT_NE(source, sources.end()) << asset.guid;
			for (const char* const variant : variants)
			{
				const std::string fullVariant{ variant };
				const bool hoppe{ fullVariant[0] == 'H' };
				std::vector<double> shapeSteps{};
				std::vector<uint32_t> shapeSignature{};
				if (hoppe)
				{
					RenderMeshData shapeMesh{};
					ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, shapeMesh));
					MeshletBuildOptions shapeOptions{};
					ASSERT_TRUE(ApplyVariant(fullVariant + "+Lhs", shapeOptions));
					BuildMeshlets(shapeMesh, shapeOptions);
					shapeSteps = StepErrorsOf(shapeMesh);
					shapeSignature = DagSignatureOf(shapeMesh);
				}
				RenderMeshData mesh{};
				ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, mesh));
				MeshletBuildOptions options{};
				ASSERT_TRUE(ApplyVariant(fullVariant, options)) << fullVariant;
				BuildMeshlets(mesh, options);
				const std::vector<double> steps{ StepErrorsOf(mesh) };
				const bool shapeMatches{ hoppe && shapeSignature == DagSignatureOf(mesh) };
				const double camera[3]{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) - asset.distance,
					0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()), 0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
				const auto project = [&](const double cx, const double cy, const double cz, const double radius, const double error)
				{
					const double dx{ cx - camera[0] }, dy{ cy - camera[1] }, dz{ cz - camera[2] };
					return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
				};
				const auto createdLevelOf = [&](const uint32_t m) -> uint32_t
				{
					const uint32_t group{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
					return group == kNoMeshletDagGroup ? 0u : mesh.dagGroups[group].level + 1u;
				};
				const auto cutAt = [&](const double threshold, std::vector<uint32_t>& chosen)
				{
					chosen.clear();
					uint64_t triangles{ 0 };
					for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
					{
						const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
						const bool root{ cull.parentError > 1.0e30f };
						if (project(cull.lodCenter[0], cull.lodCenter[1], cull.lodCenter[2], cull.lodRadius, cull.lodError) <= threshold
							&& (root || project(cull.parentCenter[0], cull.parentCenter[1], cull.parentCenter[2], cull.parentRadius, cull.parentError) > threshold))
						{
							chosen.push_back(m);
							triangles += TriangleCountOf(mesh.meshlets[m]);
						}
					}
					return triangles;
				};
				const auto describeCut = [&](const char* label, const double threshold, const std::vector<uint32_t>& chosen, const uint64_t triangles)
				{
					std::vector<uint64_t> byLevel{};
					for (const uint32_t m : chosen)
					{
						const uint32_t level{ createdLevelOf(m) };
						if (byLevel.size() <= level)
						{
							byLevel.resize(static_cast<size_t>(level) + 1u, 0);
						}
						byLevel[level] += TriangleCountOf(mesh.meshlets[m]);
					}
					std::printf("[a26c] %s,%s,%s,T %.4g,tris %llu,clusters %zu,tris/cluster %.1f,levels", asset.name, variant, label, threshold,
						triangles, chosen.size(),
						chosen.empty() ? 0.0 : static_cast<double>(triangles) / static_cast<double>(chosen.size()));
					for (size_t level = 0; level < byLevel.size(); ++level)
					{
						std::printf(" L%zu=%llu", level, byLevel[level]);
					}
					std::printf("\n");
				};
				std::vector<uint32_t> chosen{};
				const uint64_t trianglesAt08{ cutAt(kThresholdPx, chosen) };
				describeCut("T0.8", kThresholdPx, chosen, trianglesAt08);
				std::vector<unsigned char> inCut08(mesh.meshlets.size(), 0);
				for (const uint32_t m : chosen)
				{
					inCut08[m] = 1;
				}
				uint64_t lod0Triangles{ 0 };
				const uint32_t lod0Count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
				for (uint32_t m = 0; m < lod0Count; ++m)
				{
					lod0Triangles += TriangleCountOf(mesh.meshlets[m]);
				}
				std::printf("[a26c] %s,%s,LOD0,tris %llu,clusters %u,all clusters %zu\n", asset.name, variant, lod0Triangles,
					lod0Count, mesh.meshlets.size());
				if (fullVariant == "V3")
				{
					std::vector<uint32_t> lod0{};
					for (uint32_t m = 0; m < lod0Count; ++m)
					{
						AppendMeshletTriangles(mesh, m, lod0);
					}
					WriteObjWithUv(savedDir / (std::string{ "a26cut_" } + asset.name + "_L0.obj"), mesh, lod0);
				}
				for (const uint64_t target : asset.targets)
				{
					double lo{ kThresholdPx }, hi{ kThresholdPx };
					for (uint32_t i = 0; i < 60 && cutAt(hi, chosen) > target; ++i)
					{
						lo = hi;
						hi *= 2.0;
					}
					if (lo == hi)
					{
						lo = 0.5 * hi;
						for (uint32_t i = 0; i < 60 && cutAt(lo, chosen) <= target; ++i)
						{
							hi = lo;
							lo *= 0.5;
						}
					}
					for (uint32_t i = 0; i < 50; ++i)
					{
						const double mid{ 0.5 * (lo + hi) };
						(cutAt(mid, chosen) > target ? lo : hi) = mid;
					}
					const uint64_t matched{ cutAt(hi, chosen) };
					const std::string label{ "target" + std::to_string(target) };
					describeCut(label.c_str(), hi, chosen, matched);
					std::vector<uint32_t> cut{};
					for (const uint32_t m : chosen)
					{
						AppendMeshletTriangles(mesh, m, cut);
					}
					WriteObjWithUv(savedDir / (std::string{ "a26cut_" } + asset.name + "_" + fullVariant + "_" + std::to_string(target) + ".obj"), mesh, cut);
				}
				// (2) グループごと(範囲の再現は DISABLED_GroupStageTable と同じ)。
				std::vector<std::shared_ptr<const std::vector<uint32_t>>> rangeOf(mesh.meshlets.size());
				for (uint32_t m = 0; m < lod0Count; ++m)
				{
					std::vector<uint32_t> own{};
					AppendMeshletTriangles(mesh, m, own);
					rangeOf[m] = std::make_shared<const std::vector<uint32_t>>(std::move(own));
				}
				for (size_t g = 0; g < mesh.dagGroups.size(); ++g)
				{
					const MeshletDagGroup& group{ mesh.dagGroups[g] };
					std::vector<uint32_t> children{}, output{}, lod0{};
					float maxChild{ 0.0f };
					bool blocking{ false };
					bool rangeKnown{ true };
					for (const uint32_t m : group.members)
					{
						AppendMeshletTriangles(mesh, m, children);
						maxChild = std::max(maxChild, mesh.meshletCullInfo[m].lodError);
						blocking = blocking || inCut08[m] != 0;
						if (rangeOf[m] == nullptr)
						{
							rangeKnown = false;
							continue;
						}
						lod0.insert(lod0.end(), rangeOf[m]->begin(), rangeOf[m]->end());
					}
					std::vector<std::vector<uint32_t>> generatedTriangles(group.generated.size());
					std::vector<const std::vector<uint32_t>*> targets{};
					for (size_t k = 0; k < group.generated.size(); ++k)
					{
						AppendMeshletTriangles(mesh, group.generated[k], generatedTriangles[k]);
						output.insert(output.end(), generatedTriangles[k].begin(), generatedTriangles[k].end());
						targets.push_back(&generatedTriangles[k]);
					}
					if (rangeKnown)
					{
						std::vector<std::vector<uint32_t>> parts{ PartitionSourceTriangles(mesh, lod0, targets) };
						for (size_t k = 0; k < group.generated.size(); ++k)
						{
							rangeOf[group.generated[k]] = std::make_shared<const std::vector<uint32_t>>(std::move(parts[k]));
						}
					}
					const size_t sampleCount{ std::clamp<size_t>(output.size() / 3 * 8, 512, 8192) };
					const SurfaceDiff childDiff{ CompareSurfaces(mesh, output, children, sampleCount) };
					const SurfaceDiff lod0Diff{ rangeKnown ? CompareSurfaces(mesh, output, lod0, sampleCount) : SurfaceDiff{} };
					const meshopt_Bounds geo{ SphereOf(mesh, output) };
					const double groupError{ static_cast<double>(group.error) };
					const auto onLod = [&](const double e) { return project(group.center[0], group.center[1], group.center[2], group.radius, e); };
					const auto onGeo = [&](const double e) { return project(geo.center[0], geo.center[1], geo.center[2], geo.radius, e); };
					std::printf("[a26b] %s,%s,%zu,%u,%d,%zu,%zu,%zu,%.6g,%.6g,%.6g,%.4g,%.4g,%.6g,%s,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g\n",
						asset.name, variant, g, group.level + 1u, blocking ? 1 : 0, group.members.size(), output.size() / 3, lod0.size() / 3, childDiff.p99,
						lod0Diff.p99, lod0Diff.max, lod0Diff.normalMean, lod0Diff.normalP95, steps[g],
						shapeMatches ? std::to_string(shapeSteps[g]).c_str() : "", static_cast<double>(maxChild), groupError, static_cast<double>(group.radius),
						static_cast<double>(geo.radius), onLod(groupError), onGeo(groupError), onGeo(lod0Diff.p99), onGeo(lod0Diff.max),
						onLod(static_cast<double>(maxChild)), onLod(steps[g]));
				}
				std::fflush(stdout);
			}
		}
	}
}

namespace zen::test
{
	// 選択の上限(神託)の計測用(MeshletCookQuality.md §28。合否なし・opt-in): cook 済みメッシュのクラスタごとの三角形数と
	// カリング情報(MeshletCullInfo 48 B。lodError / parentError を書き換えて実行時の切り口を変える実験の入力)をそのまま書き出す。
	// 入力 = <Sandbox>/Saved/MeshletOracle/guids.txt(1 行 1 GUID の hex 32 文字 = Cooked の <guid>.znasset の名前の元)。
	// 出力 = <Sandbox>/Saved/MeshletOracle/<hex>.cull: uint32 clusterCount, uint32 paged, 以後クラスタごとに uint32 triangleCount + 48 B。
	// ページ化メッシュの値は根ブロック(全クラスタの見出しとカリング情報)から読む(_pad0/_pad1 はページ番号)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletOracleAudit.*
	TEST(MeshletOracleAudit, DISABLED_DumpCullInfo)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path dir{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletOracle" };
		std::ifstream list{ dir / "guids.txt" };
		ASSERT_TRUE(list.good()) << (dir / "guids.txt").string();
		std::string line{};
		uint32_t dumped{ 0 };
		while (std::getline(list, line))
		{
			if (line.size() < 32)
			{
				continue;
			}
			// 行 = "<hex> [<cookedDir>]"(2 語目があればその置き場の product を読む = §52.2 の変種 cook)。
			std::string hex{ line.substr(0, 32) };
			std::filesystem::path readDir{ cookedDir };
			std::string tagSuffix{};
			{
				std::istringstream words{ line.substr(32) };
				std::string overrideDir{};
				if (words >> overrideDir && !overrideDir.empty())
				{
					readDir = std::filesystem::path{ overrideDir };
					tagSuffix = "." + readDir.parent_path().filename().string();
				}
			}
			// Cooked のファイル名 = GUID の文字列形(bytes_le の UUID)。
			auto byteAt = [&](const size_t i) { return hex.substr(i * 2, 2); };
			const std::string name{ byteAt(3) + byteAt(2) + byteAt(1) + byteAt(0) + "-" + byteAt(5) + byteAt(4) + "-" + byteAt(7) + byteAt(6) + "-"
				+ byteAt(8) + byteAt(9) + "-" + byteAt(10) + byteAt(11) + byteAt(12) + byteAt(13) + byteAt(14) + byteAt(15) };
			const std::u8string path{ (readDir / (name + ".znasset")).u8string() };
			LoadedRenderMesh mesh{};
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), mesh)) << name;
			const RenderMeshView& view{ mesh.view };
			std::vector<uint32_t> triangles{};
			std::vector<MeshletCullInfo> cull{};
			if (view.streaming.paged)
			{
				const MeshStreamingView& st{ view.streaming };
				const auto* const headers{ reinterpret_cast<const StaticMeshMeshlet*>(st.rootBlock.data() + st.root.meshletViewOffset) };
				const auto* const infos{ reinterpret_cast<const MeshletCullInfo*>(st.rootBlock.data() + st.root.cullInfoOffset) };
				for (uint32_t c = 0; c < st.clusterCount; ++c)
				{
					triangles.push_back((headers[c].counts >> 8) & 0xFFu);
					cull.push_back(infos[c]);
				}
			}
			else
			{
				ASSERT_EQ(view.meshlets.size(), view.meshletCullInfo.size()) << name;
				for (size_t c = 0; c < view.meshlets.size(); ++c)
				{
					triangles.push_back((view.meshlets[c].counts >> 8) & 0xFFu);
					cull.push_back(view.meshletCullInfo[c]);
				}
			}
			std::ofstream out{ dir / (hex + tagSuffix + ".cull"), std::ios::binary };
			const uint32_t head[2]{ static_cast<uint32_t>(cull.size()), view.streaming.paged ? 1u : 0u };
			out.write(reinterpret_cast<const char*>(head), sizeof(head));
			for (size_t c = 0; c < cull.size(); ++c)
			{
				out.write(reinterpret_cast<const char*>(&triangles[c]), sizeof(uint32_t));
				out.write(reinterpret_cast<const char*>(&cull[c]), sizeof(MeshletCullInfo));
			}
			ASSERT_TRUE(out.good()) << name;
			std::printf("[a28cull] %s %s clusters %zu paged %u\n", hex.c_str(), name.c_str(), cull.size(), head[1]);
			++dumped;
		}
		EXPECT_GT(dumped, 0u);
	}

	// §52 C2 の計測用(合否なし・opt-in): cook 済み(非ページ化)メッシュのクラスタの三角形を、頂点番号付きで書き出す
	// (UE の単段の出力を Zen の DAG の段に接続できるかを、グループ境界の頂点の一致で調べる入力)。
	// 入力 = <Sandbox>/Saved/MeshletOracle/geom_guids.txt(DumpCullInfo と同じ書き方)。
	// 出力 = <Sandbox>/Saved/MeshletOracle/<hex>.geom: uint32 vertexCount, 頂点ごとに float position[3] normal[3] uv[2] tangent[4](48 B)、
	//        uint32 clusterCount, クラスタごとに uint32 triangleCount, uint32 materialSlot, 三角形ごとに uint32 × 3(頂点番号)。
	TEST(MeshletOracleAudit, DISABLED_DumpClusterGeometry)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path dir{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletOracle" };
		std::ifstream list{ dir / "geom_guids.txt" };
		ASSERT_TRUE(list.good()) << (dir / "geom_guids.txt").string();
		std::string hex{};
		uint32_t dumped{ 0 };
		while (std::getline(list, hex))
		{
			if (hex.size() < 32)
			{
				continue;
			}
			hex.resize(32);
			auto byteAt = [&](const size_t i) { return hex.substr(i * 2, 2); };
			const std::string name{ byteAt(3) + byteAt(2) + byteAt(1) + byteAt(0) + "-" + byteAt(5) + byteAt(4) + "-" + byteAt(7) + byteAt(6) + "-"
				+ byteAt(8) + byteAt(9) + "-" + byteAt(10) + byteAt(11) + byteAt(12) + byteAt(13) + byteAt(14) + byteAt(15) };
			const std::u8string path{ (cookedDir / (name + ".znasset")).u8string() };
			LoadedRenderMesh mesh{};
			ASSERT_TRUE(ReadMeshAssetFile(path.c_str(), mesh)) << name;
			const RenderMeshView& view{ mesh.view };
			ASSERT_FALSE(view.streaming.paged) << name << " はページ化(未対応)";
			std::ofstream out{ dir / (hex + ".geom"), std::ios::binary };
			const uint32_t vertexCount{ static_cast<uint32_t>(view.vertices.size()) };
			out.write(reinterpret_cast<const char*>(&vertexCount), sizeof(vertexCount));
			for (const StaticMeshVertex& v : view.vertices)
			{
				out.write(reinterpret_cast<const char*>(v.position), sizeof(v.position));
				out.write(reinterpret_cast<const char*>(v.normal), sizeof(v.normal));
				out.write(reinterpret_cast<const char*>(v.uv), sizeof(v.uv));
				out.write(reinterpret_cast<const char*>(v.tangent), sizeof(v.tangent));
			}
			const uint32_t clusterCount{ static_cast<uint32_t>(view.meshlets.size()) };
			out.write(reinterpret_cast<const char*>(&clusterCount), sizeof(clusterCount));
			for (const StaticMeshMeshlet& m : view.meshlets)
			{
				const uint32_t triangleCount{ (m.counts >> 8) & 0xFFu };
				const uint32_t materialSlot{ m.counts >> 16 };
				out.write(reinterpret_cast<const char*>(&triangleCount), sizeof(triangleCount));
				out.write(reinterpret_cast<const char*>(&materialSlot), sizeof(materialSlot));
				for (uint32_t t = 0; t < triangleCount; ++t)
				{
					const uint32_t packed{ view.meshletTriangles[m.triangleOffset + t] };
					const uint32_t ids[3]{ view.meshletVertices[m.vertexOffset + (packed & 0xFFu)], view.meshletVertices[m.vertexOffset + ((packed >> 8) & 0xFFu)],
						view.meshletVertices[m.vertexOffset + ((packed >> 16) & 0xFFu)] };
					out.write(reinterpret_cast<const char*>(ids), sizeof(ids));
				}
			}
			ASSERT_TRUE(out.good()) << name;
			std::printf("[a52geom] %s %s vertices %u clusters %u\n", hex.c_str(), name.c_str(), vertexCount, clusterCount);
			++dumped;
		}
		EXPECT_GT(dumped, 0u);
	}
}

namespace zen::test
{
	// 視点に依らない LOD 誤差の式を当てはめるための、グループごとの説明変数(MeshletCookQuality.md §29。合否なし・opt-in)。
	// 入力 = <Sandbox>/Saved/MeshletLodFit/guids.txt(1 行 1 GUID の hex 32 文字)。資産ごとに cook の入力から既定(V3)で BuildMeshlets し、
	// cook 済みのカリング情報と同じか(クラスタの並びを除いた 40 B の記録の多重集合)を確かめてから、グループごとの説明変数を
	// <hex>.feat.csv に書く。グループの鍵 = (中心・半径・誤差)= cook 済みのメンバーの parentCenter / parentRadius / parentError。
	// 差の統計は両方向(出力 → 相手・相手 → 出力)の面積一様な標本を合わせたもの。相手 = LOD0(グループが覆う範囲。§26 と同じ分け方)と子の切り口。
	//   d = 最近点距離、θ = 補間法線の角度(度)、tan = tan(min(θ, 75°))、uvW = 最近点での UV0 の差 × その三角形の UV 1 単位の長さ(m)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletLodFitAudit.*
	namespace lod_fit
	{
		using namespace stage_gap;

		struct UvSample final
		{
			D3 p;
			D3 n;
			double u;
			double v;
		};

		// 面積一様な標本を約 target 個(SampleSurface と同じ配り方。頂点・辺の中点は入れない)。
		[[nodiscard]] std::vector<UvSample> SampleWithUv(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const size_t target)
		{
			std::vector<UvSample> out{};
			const size_t triangles{ indices.size() / 3 };
			std::vector<double> areas(triangles);
			double total{ 0.0 };
			for (size_t t = 0; t < triangles; ++t)
			{
				const D3 a{ PositionOf(mesh, indices[t * 3]) }, b{ PositionOf(mesh, indices[t * 3 + 1]) }, c{ PositionOf(mesh, indices[t * 3 + 2]) };
				areas[t] = 0.5 * Length(Cross(Sub(b, a), Sub(c, a)));
				total += areas[t];
			}
			if (total <= 0.0)
			{
				return out;
			}
			constexpr double kG{ 1.32471795724474602596 };
			const double a1{ 1.0 / kG }, a2{ 1.0 / (kG * kG) };
			uint64_t sequence{ 0 };
			double accumulated{ 0.0 };
			uint64_t emitted{ 0 };
			for (size_t t = 0; t < triangles; ++t)
			{
				accumulated += areas[t] / total * static_cast<double>(target);
				const uint64_t until{ static_cast<uint64_t>(std::floor(accumulated)) };
				const StaticMeshVertex& va{ mesh.vertices[indices[t * 3]] };
				const StaticMeshVertex& vb{ mesh.vertices[indices[t * 3 + 1]] };
				const StaticMeshVertex& vc{ mesh.vertices[indices[t * 3 + 2]] };
				for (; emitted < until; ++emitted)
				{
					double u{ std::fmod(0.5 + a1 * static_cast<double>(sequence), 1.0) };
					double v{ std::fmod(0.5 + a2 * static_cast<double>(sequence), 1.0) };
					++sequence;
					if (u + v > 1.0)
					{
						u = 1.0 - u;
						v = 1.0 - v;
					}
					const double w{ 1.0 - u - v };
					UvSample s{};
					s.p = { va.position[0] * w + vb.position[0] * u + vc.position[0] * v, va.position[1] * w + vb.position[1] * u + vc.position[1] * v,
						va.position[2] * w + vb.position[2] * u + vc.position[2] * v };
					s.n = NormalizedOrZero(D3{ va.normal[0] * w + vb.normal[0] * u + vc.normal[0] * v, va.normal[1] * w + vb.normal[1] * u + vc.normal[1] * v,
						va.normal[2] * w + vb.normal[2] * u + vc.normal[2] * v });
					s.u = va.uv[0] * w + vb.uv[0] * u + vc.uv[0] * v;
					s.v = va.uv[1] * w + vb.uv[1] * u + vc.uv[1] * v;
					out.push_back(s);
				}
			}
			return out;
		}

		struct FitDiff final
		{
			double dMean{ 0.0 }, dP50{ 0.0 }, dP90{ 0.0 }, dP99{ 0.0 }, dMax{ 0.0 };
			double nMean{ 0.0 }, nP95{ 0.0 };
			double tanMean{ 0.0 }, tanP95{ 0.0 };
			double uvMean{ 0.0 }, uvP50{ 0.0 }, uvP90{ 0.0 }, uvValid{ 0.0 };
			double cMean{ 0.0 }, cP99{ 0.0 }; // d + 出力の平均辺長 × tan の平均・P99
		};

		[[nodiscard]] double MeanOf(const std::vector<double>& values)
		{
			double sum{ 0.0 };
			for (const double x : values)
			{
				sum += x;
			}
			return values.empty() ? 0.0 : sum / static_cast<double>(values.size());
		}

		[[nodiscard]] FitDiff CompareWithUv(const RenderMeshData& mesh, const std::vector<uint32_t>& output, const std::vector<uint32_t>& other,
			const size_t samples, const double outputMeanEdge)
		{
			FitDiff out{};
			if (output.empty() || other.empty())
			{
				return out;
			}
			const double maxAngle{ static_cast<double>(Math::DegreesToRadians(75.0f)) };
			std::vector<double> distances{}, angles{}, tangents{}, uvs{}, combined{};
			size_t uvTotal{ 0 };
			const auto oneWay = [&](const std::vector<uint32_t>& from, const std::vector<uint32_t>& to)
			{
				const TriangleBvh bvh{ mesh, to };
				for (const UvSample& s : SampleWithUv(mesh, from, samples))
				{
					const TriangleBvh::Hit hit{ bvh.Nearest(s.p) };
					if (hit.triangle == UINT32_MAX)
					{
						continue;
					}
					const double d{ std::sqrt(hit.closest.distanceSq) };
					const double cosine{ std::clamp(Dot(s.n, bvh.NormalAt(hit)), -1.0, 1.0) };
					const double angle{ std::acos(cosine) };
					const double tangent{ std::tan(std::min(angle, maxAngle)) };
					distances.push_back(d);
					angles.push_back(static_cast<double>(Math::RadiansToDegrees(static_cast<float>(angle))));
					tangents.push_back(tangent);
					combined.push_back(d + outputMeanEdge * tangent);
					const uint32_t t{ hit.triangle };
					const StaticMeshVertex& va{ mesh.vertices[to[t * 3]] };
					const StaticMeshVertex& vb{ mesh.vertices[to[t * 3 + 1]] };
					const StaticMeshVertex& vc{ mesh.vertices[to[t * 3 + 2]] };
					const double hu{ va.uv[0] * hit.closest.u + vb.uv[0] * hit.closest.v + vc.uv[0] * hit.closest.w };
					const double hv{ va.uv[1] * hit.closest.u + vb.uv[1] * hit.closest.v + vc.uv[1] * hit.closest.w };
					// UV の差を、最近点の三角形の UV → 位置の微分(∂p/∂u・∂p/∂v)で長さに換える(異方的な UV でも方向ごとに正しい)。
					// UV が退化した三角形(行列式 ≈ 0)の標本は数えず、uvValid(UV を測れた標本の割合)に出す。
					const D3 pa{ PositionOf(mesh, to[t * 3]) }, pb{ PositionOf(mesh, to[t * 3 + 1]) }, pc{ PositionOf(mesh, to[t * 3 + 2]) };
					const D3 e1{ Sub(pb, pa) }, e2{ Sub(pc, pa) };
					const double du1{ static_cast<double>(vb.uv[0]) - va.uv[0] }, dv1{ static_cast<double>(vb.uv[1]) - va.uv[1] };
					const double du2{ static_cast<double>(vc.uv[0]) - va.uv[0] }, dv2{ static_cast<double>(vc.uv[1]) - va.uv[1] };
					const double det{ du1 * dv2 - du2 * dv1 };
					++uvTotal;
					if (std::abs(det) > 1.0e-14)
					{
						const D3 dpdu{ Mul(Sub(Mul(e1, dv2), Mul(e2, dv1)), 1.0 / det) };
						const D3 dpdv{ Mul(Sub(Mul(e2, du1), Mul(e1, du2)), 1.0 / det) };
						uvs.push_back(Length(Add(Mul(dpdu, s.u - hu), Mul(dpdv, s.v - hv))));
					}
				}
			};
			oneWay(output, other);
			oneWay(other, output);
			out.dMean = MeanOf(distances);
			out.dMax = distances.empty() ? 0.0 : *std::max_element(distances.begin(), distances.end());
			out.dP50 = Quantile(distances, 0.5);
			out.dP90 = Quantile(distances, 0.9);
			out.dP99 = Quantile(std::move(distances), 0.99);
			out.nMean = MeanOf(angles);
			out.nP95 = Quantile(std::move(angles), 0.95);
			out.tanMean = MeanOf(tangents);
			out.tanP95 = Quantile(std::move(tangents), 0.95);
			out.uvValid = uvTotal == 0 ? 0.0 : static_cast<double>(uvs.size()) / static_cast<double>(uvTotal);
			if (uvs.empty())
			{
				// 測れなかった(0 と区別する)。
				out.uvMean = out.uvP50 = out.uvP90 = std::numeric_limits<double>::quiet_NaN();
			}
			else
			{
				out.uvMean = MeanOf(uvs);
				out.uvP50 = Quantile(uvs, 0.5);
				out.uvP90 = Quantile(std::move(uvs), 0.9);
			}
			out.cMean = MeanOf(combined);
			out.cP99 = Quantile(std::move(combined), 0.99);
			return out;
		}

		[[nodiscard]] double AreaOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			double sum{ 0.0 };
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				const D3 a{ PositionOf(mesh, indices[t]) }, b{ PositionOf(mesh, indices[t + 1]) }, c{ PositionOf(mesh, indices[t + 2]) };
				sum += 0.5 * Length(Cross(Sub(b, a), Sub(c, a)));
			}
			return sum;
		}

		// 位置で同一視した辺のうち、三角形列の中で 1 回しか使われない辺(外周)の割合。
		[[nodiscard]] double BorderEdgeFraction(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			std::map<std::array<float, 3>, uint32_t> ids{};
			const auto idOf = [&](const uint32_t v)
			{
				const float* const p{ mesh.vertices[v].position };
				return ids.emplace(std::array<float, 3>{ p[0], p[1], p[2] }, static_cast<uint32_t>(ids.size())).first->second;
			};
			std::vector<uint64_t> edges{};
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ idOf(indices[t + k]) }, b{ idOf(indices[t + (k + 1) % 3]) };
					if (a != b)
					{
						edges.push_back((static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b));
					}
				}
			}
			std::sort(edges.begin(), edges.end());
			size_t unique{ 0 }, border{ 0 };
			for (size_t i = 0; i < edges.size();)
			{
				size_t j{ i + 1 };
				while (j < edges.size() && edges[j] == edges[i])
				{
					++j;
				}
				++unique;
				border += j - i == 1 ? 1u : 0u;
				i = j;
			}
			return unique == 0 ? 0.0 : static_cast<double>(border) / static_cast<double>(unique);
		}

		// クラスタの記録(カリング情報のパディングを除く 40 B + 見出しの counts = 頂点数・三角形数)を並べ替えた列。cook 済みと build の比較用
		// (ページ化で並びが変わっても比べられる)。保証するのは「クラスタごとの球・誤差・頂点数・三角形数の組の多重集合が同じ」まで。
		// 頂点の位置・属性・index そのものは比べない(同じ入力・同じ既定の build なので同じとみなす)。
		[[nodiscard]] std::vector<std::array<float, 11>> SortedCullRecords(const MeshletCullInfo* infos, const StaticMeshMeshlet* headers, const size_t count)
		{
			std::vector<std::array<float, 11>> out(count);
			for (size_t c = 0; c < count; ++c)
			{
				const MeshletCullInfo& i{ infos[c] };
				out[c] = { i.lodCenter[0], i.lodCenter[1], i.lodCenter[2], i.lodRadius, i.lodError, i.parentCenter[0], i.parentCenter[1], i.parentCenter[2],
					i.parentRadius, i.parentError, static_cast<float>(headers[c].counts & 0xFFFFu) };
			}
			std::sort(out.begin(), out.end());
			return out;
		}
	}

	TEST(MeshletLodFitAudit, DISABLED_GroupFeatures)
	{
		using namespace lod_fit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path dir{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletLodFit" };
		std::ifstream list{ dir / "guids.txt" };
		ASSERT_TRUE(list.good()) << (dir / "guids.txt").string();
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		// options.txt(任意): 1 行 1 つの `鍵=値`。sparse=0 で simplifySparse を切る(§25.7 より前の cook = §28〜§29 の神託の DAG を再現する)。
		// coverageResolution=N で §43 の被覆の差の格子の長辺(既定 128)。
		MeshletBuildOptions buildOptions{};
		uint32_t coverageResolution{ 128 };
		if (std::ifstream optionsFile{ dir / "options.txt" }; optionsFile.good())
		{
			std::string line{};
			while (std::getline(optionsFile, line))
			{
				const size_t eq{ line.find('=') };
				if (eq == std::string::npos)
				{
					continue;
				}
				const std::string key{ line.substr(0, eq) };
				const std::string value{ line.substr(eq + 1) };
				if (key == "sparse")
				{
					buildOptions.simplifySparse = value != "0";
				}
				else if (key == "simplifier")
				{
					// §44: simplifier=hoppe で Hoppe(既定の設定)の DAG と返り値を出す(cook 側も同じ変種で cook した資産と突き合わせる)。
					buildOptions.simplifier = value == "hoppe" ? MeshletSimplifier::Hoppe : MeshletSimplifier::Meshopt;
				}
				else if (key == "coverageResolution")
				{
					coverageResolution = static_cast<uint32_t>(std::stoul(value));
				}
				else if (key == "viewImportance")
				{
					// §45: 多方向レンダリングの重要度(measure = 測るだけ = DAG と誤差は cook 済みと同じ / scale / length)。列 vi* に出す。
					buildOptions.viewImportance = value == "measure" ? MeshletViewImportanceMode::Measure : value == "scale" ? MeshletViewImportanceMode::Scale
						: value == "length" ? MeshletViewImportanceMode::Length : value == "rank" ? MeshletViewImportanceMode::Rank : MeshletViewImportanceMode::Off;
				}
				else if (key == "viewDirections")
				{
					buildOptions.viewImportanceDirections = static_cast<uint32_t>(std::stoul(value));
				}
				else if (key == "viewResolution")
				{
					buildOptions.viewImportanceResolution = static_cast<uint32_t>(std::stoul(value));
				}
				else if (key == "viewExponent")
				{
					buildOptions.viewImportanceExponent = std::stof(value);
				}
				else if (key == "viewScale")
				{
					buildOptions.viewImportanceScale = std::stof(value);
				}
				std::printf("[lodfit] option %s=%s\n", key.c_str(), value.c_str());
			}
		}
		std::string hex{};
		uint32_t written{ 0 };
		while (std::getline(list, hex))
		{
			if (hex.size() < 32)
			{
				continue;
			}
			hex.resize(32);
			const auto source{ sources.find(hex) };
			ASSERT_NE(source, sources.end()) << hex;
			RenderMeshData mesh{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, mesh)) << hex;
			std::vector<MeshletViewImportance> viewRecords{};
			buildOptions.viewImportanceRecords = &viewRecords;
			const PlatformInstant buildStart{ PlatformInstant::Now() };
			BuildMeshlets(mesh, buildOptions);
			const double buildSeconds{ buildStart.ElapsedAsSeconds() };
			if (buildOptions.viewImportance != MeshletViewImportanceMode::Off)
			{
				ASSERT_EQ(viewRecords.size(), mesh.dagGroups.size()) << hex;
			}
			// cook 済みのカリング情報と同じ DAG か(既定の cook = この build。options.txt で変えたときは一致しなくてよい)。
			auto byteAt = [&](const size_t i) { return hex.substr(i * 2, 2); };
			const std::string name{ byteAt(3) + byteAt(2) + byteAt(1) + byteAt(0) + "-" + byteAt(5) + byteAt(4) + "-" + byteAt(7) + byteAt(6) + "-"
				+ byteAt(8) + byteAt(9) + "-" + byteAt(10) + byteAt(11) + byteAt(12) + byteAt(13) + byteAt(14) + byteAt(15) };
			const std::u8string cookedPath{ (cookedDir / (name + ".znasset")).u8string() };
			LoadedRenderMesh cooked{};
			ASSERT_TRUE(ReadMeshAssetFile(cookedPath.c_str(), cooked)) << name;
			const RenderMeshView& view{ cooked.view };
			const MeshletCullInfo* cookedInfos{ view.meshletCullInfo.data() };
			const StaticMeshMeshlet* cookedHeaders{ view.meshlets.data() };
			size_t cookedCount{ view.meshletCullInfo.size() };
			if (view.streaming.paged)
			{
				cookedInfos = reinterpret_cast<const MeshletCullInfo*>(view.streaming.rootBlock.data() + view.streaming.root.cullInfoOffset);
				cookedHeaders = reinterpret_cast<const StaticMeshMeshlet*>(view.streaming.rootBlock.data() + view.streaming.root.meshletViewOffset);
				cookedCount = view.streaming.clusterCount;
			}
			else
			{
				ASSERT_EQ(view.meshlets.size(), cookedCount) << name;
			}
			ASSERT_EQ(mesh.meshlets.size(), mesh.meshletCullInfo.size()) << hex;
			const bool same{ SortedCullRecords(cookedInfos, cookedHeaders, cookedCount)
				== SortedCullRecords(mesh.meshletCullInfo.data(), mesh.meshlets.data(), mesh.meshletCullInfo.size()) };
			EXPECT_TRUE(same) << hex << ": build と cook 済みのカリング情報が違う";

			const uint32_t lod0Count{ mesh.meshletLods.empty() ? 0u : mesh.meshletLods.front().meshletCount };
			std::vector<std::shared_ptr<const std::vector<uint32_t>>> rangeOf(mesh.meshlets.size());
			for (uint32_t m = 0; m < lod0Count; ++m)
			{
				std::vector<uint32_t> own{};
				AppendMeshletTriangles(mesh, m, own);
				rangeOf[m] = std::make_shared<const std::vector<uint32_t>>(std::move(own));
			}
			std::ofstream csv{ dir / (hex + ".feat.csv") };
			csv << "group,level,members,generated,childTris,outTris,lod0Tris,areaOut,areaLod0,edgeOut,edgeChild,edgeLod0,step,maxChild,groupError,"
				   "cx,cy,cz,radius,geoRadius,borderOut,sameAsCooked";
			for (const char* const prefix : { "l", "c" })
			{
				for (const char* const column :
					{ "dMean", "dP50", "dP90", "dP99", "dMax", "nMean", "nP95", "tanMean", "tanP95", "uvMean", "uvP50", "uvP90", "uvValid", "cMean", "cP99" })
				{
					csv << "," << prefix << column;
				}
			}
			// §43: 被覆(シルエット)の差(MeshletCoverageDeviationOf)。l* = LOD0 の範囲に対して、c* = 子に対して。
			csv << ",lCovH,lCovAP,lCovLost,cCovH,cCovAP,cCovLost";
			// §45: 多方向レンダリングの重要度(viewImportance=... のときだけ値が入る。Off なら全部 0)。画素数は方向の和。
			csv << ",viDirs,viExposure,viCovered,viVisible,viPerimeter,viSilhouette,viD8,viD32,viPixel,viLength\n";
			double coverageSeconds{ 0.0 };
			for (size_t g = 0; g < mesh.dagGroups.size(); ++g)
			{
				const MeshletDagGroup& group{ mesh.dagGroups[g] };
				std::vector<uint32_t> children{}, output{}, lod0{};
				float maxChild{ 0.0f };
				bool rangeKnown{ true };
				for (const uint32_t m : group.members)
				{
					AppendMeshletTriangles(mesh, m, children);
					maxChild = std::max(maxChild, mesh.meshletCullInfo[m].lodError);
					if (rangeOf[m] == nullptr)
					{
						rangeKnown = false;
						continue;
					}
					lod0.insert(lod0.end(), rangeOf[m]->begin(), rangeOf[m]->end());
				}
				std::vector<std::vector<uint32_t>> generatedTriangles(group.generated.size());
				std::vector<const std::vector<uint32_t>*> targets{};
				for (size_t k = 0; k < group.generated.size(); ++k)
				{
					AppendMeshletTriangles(mesh, group.generated[k], generatedTriangles[k]);
					output.insert(output.end(), generatedTriangles[k].begin(), generatedTriangles[k].end());
					targets.push_back(&generatedTriangles[k]);
				}
				if (rangeKnown)
				{
					std::vector<std::vector<uint32_t>> parts{ PartitionSourceTriangles(mesh, lod0, targets) };
					for (size_t k = 0; k < group.generated.size(); ++k)
					{
						rangeOf[group.generated[k]] = std::make_shared<const std::vector<uint32_t>>(std::move(parts[k]));
					}
				}
				const size_t sampleCount{ std::clamp<size_t>(output.size() / 3 * 8, 512, 8192) };
				const double edgeOut{ MeanEdgeOf(mesh, output) };
				const FitDiff lod0Diff{ rangeKnown ? CompareWithUv(mesh, output, lod0, sampleCount, edgeOut) : FitDiff{} };
				const FitDiff childDiff{ CompareWithUv(mesh, output, children, sampleCount, edgeOut) };
				char line[512]{};
				std::snprintf(line, sizeof(line), "%zu,%u,%zu,%zu,%zu,%zu,%zu,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.6g,%d", g,
					group.level + 1u, group.members.size(), group.generated.size(), children.size() / 3, output.size() / 3, lod0.size() / 3, AreaOf(mesh, output),
					AreaOf(mesh, lod0), edgeOut, MeanEdgeOf(mesh, children), MeanEdgeOf(mesh, lod0),
					static_cast<double>(group.error) - static_cast<double>(maxChild), static_cast<double>(maxChild), static_cast<double>(group.error),
					static_cast<double>(group.center[0]), static_cast<double>(group.center[1]), static_cast<double>(group.center[2]),
					static_cast<double>(group.radius), GeometryRadiusOf(mesh, output), BorderEdgeFraction(mesh, output), same ? 1 : 0);
				csv << line;
				for (const FitDiff* const d : { &lod0Diff, &childDiff })
				{
					std::snprintf(line, sizeof(line), ",%.6g,%.6g,%.6g,%.6g,%.6g,%.5g,%.5g,%.5g,%.5g,%.6g,%.6g,%.6g,%.4g,%.6g,%.6g", d->dMean, d->dP50, d->dP90,
						d->dP99, d->dMax, d->nMean, d->nP95, d->tanMean, d->tanP95, d->uvMean, d->uvP50, d->uvP90, d->uvValid, d->cMean, d->cP99);
					csv << line;
				}
				const PlatformInstant coverageStart{ PlatformInstant::Now() };
				const MeshletCoverageDeviation lod0Coverage{ rangeKnown ? MeshletCoverageDeviationOf(mesh, lod0, output, coverageResolution)
					: MeshletCoverageDeviation{} };
				const MeshletCoverageDeviation childCoverage{ MeshletCoverageDeviationOf(mesh, children, output, coverageResolution) };
				coverageSeconds += coverageStart.ElapsedAsSeconds();
				std::snprintf(line, sizeof(line), ",%.6g,%.6g,%.5g,%.6g,%.6g,%.5g", lod0Coverage.hausdorff, lod0Coverage.areaPerPerimeter,
					lod0Coverage.lostAreaFraction, childCoverage.hausdorff, childCoverage.areaPerPerimeter, childCoverage.lostAreaFraction);
				csv << line;
				const MeshletViewImportance vi{ g < viewRecords.size() ? viewRecords[g] : MeshletViewImportance{} };
				std::snprintf(line, sizeof(line), ",%u,%.5g,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%.6g,%.6g\n", vi.directionsVisible, vi.Exposure(),
					static_cast<uint64_t>(vi.coveredPixels), static_cast<uint64_t>(vi.visiblePixels),
					static_cast<uint64_t>(vi.perimeterPixels), static_cast<uint64_t>(vi.silhouettePixels),
					static_cast<uint64_t>(vi.diff8Pixels), static_cast<uint64_t>(vi.diff32Pixels), vi.pixelWorld, vi.LengthError());
				csv << line;
			}
			ASSERT_TRUE(csv.good()) << hex;
			std::printf("[lodfit] %s groups %zu clusters %zu sameAsCooked %d coverage %.3f s build %.3f s\n", hex.c_str(), mesh.dagGroups.size(),
				mesh.meshlets.size(), same ? 1 : 0, coverageSeconds, buildSeconds);
			std::fflush(stdout);
			++written;
		}
		EXPECT_GT(written, 0u);
	}
}
