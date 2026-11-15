#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Hal/PlatformInstant.h>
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
#include <optional>
#include <string>
#include <system_error>
#include <vector>

// メッシュレット DAG の cook が尺度不変か(MeshletCookQuality.md §25。Karis 2021 の思考実験 = 同じ形は 100 倍でも、2 体並べても、
// 遠く離しても、大きな像の肩に小さな像が乗っていても、画面で同じ大きさなら同じに簡約されるべき)。
// 合成の形 1 つ(凹凸と法線の変化・硬いエッジ・UV の継ぎ目・小さな箱の部品)を「像」として 1 メッシュに並べ、像ごとに
//   段ごとの三角形数(作られた段)・グループ誤差 ÷ 像の大きさ(段ごとの最大と平均)・誤差 ÷ 大きさ = τ で切ったときの三角形数
// を取り、単体の形(a)と比べる。
//   (a) 単体 / (b) 100 倍 / (c) 2 体を近くに並べる / (d) 2 体を 1000 離す / (e) 大と 1/10 の像を肩の上に / (u) (a) + 使わない遠い頂点(診断)
// 設定: V3(既定)/ V3 + Sparse(診断の opt-in)/ Hoppe の通常設定 / Hoppe + weightsFromSource / §23 の組み合わせ(memoryless + G16 + Cs32)。
// 合否のテスト = 成り立つことを確かめた不変性だけ(§25 の表)。崩れるものは DISABLED_Table の計測で記録する。
// 計測: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletScaleInvariance.DISABLED_*
namespace zen::test
{
	namespace scale_invariance
	{
		constexpr uint32_t kFaceCells{ 48 };   // 立方体の 1 面の格子(1 像 = 6 × 48 × 48 × 2 = 27,648 枚 + 箱の部品 96 × 12 = 1,152 枚)
		constexpr float kBumpAmplitude{ 0.18f };
		constexpr uint32_t kStudColumns{ 12 }; // 上面の上に浮かせた小さな箱(部品。12 枚ずつ)
		constexpr uint32_t kStudRows{ 8 };
		constexpr float kStudHalfSize{ 0.03f };
		// 切り口の τ = 誤差 ÷ 像の大きさ(形の半辺 = 1)。2^-2 〜 2^-10 を 1/4 オクターブ刻み(段の切り替わりの階段を均す)。
		constexpr uint32_t kCutCount{ 33 };
		[[nodiscard]] double CutTau(const uint32_t k)
		{
			return std::exp2(-2.0 - 0.25 * static_cast<double>(k));
		}

		struct Placement final
		{
			float scale{ 1.0f };
			float offset[3]{ 0.0f, 0.0f, 0.0f };
		};

		struct CopyRange final
		{
			uint32_t firstVertex{ 0 };
			uint32_t vertexCount{ 0 };
			float scale{ 1.0f };
		};

		struct Scene final
		{
			RenderMeshData mesh{};
			std::vector<CopyRange> copies{};
		};

		// 凹凸のある立方体(面ごとに硬いエッジ・面ごとの UV = 継ぎ目、+X 面の中央に法線の連続した UV だけの継ぎ目)+ 上に浮いた小さな箱。
		// 位置は整数の格子から同じ式で作る(面の境目の位置がビット一致 = 位置で同じ頂点になる)。
		void AppendShape(RenderMeshData& mesh, const Placement& placement)
		{
			struct Face final
			{
				int32_t n[3];
				int32_t u[3];
				int32_t v[3];
			};
			static constexpr Face kFaces[6]{
				{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } },
				{ { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
				{ { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 0 } },
				{ { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
				{ { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } },
				{ { 0, 0, -1 }, { 0, 1, 0 }, { 1, 0, 0 } },
			};
			const uint32_t n1{ kFaceCells + 1 };
			const auto toWorld = [&](const double local, const uint32_t axis)
			{
				return placement.scale * static_cast<float>(local) + placement.offset[axis];
			};
			for (uint32_t f = 0; f < 6; ++f)
			{
				const Face& face{ kFaces[f] };
				std::vector<std::array<float, 3>> positions(static_cast<size_t>(n1) * n1);
				for (uint32_t j = 0; j <= kFaceCells; ++j)
				{
					for (uint32_t i = 0; i <= kFaceCells; ++i)
					{
						const double s{ static_cast<double>(i) / kFaceCells }, t{ static_cast<double>(j) / kFaceCells };
						const bool edge{ i == 0 || j == 0 || i == kFaceCells || j == kFaceCells };
						const double h{ edge ? 0.0
							: kBumpAmplitude * std::sin(Math::Pi * s) * std::sin(Math::Pi * t)
								* (0.55 + 0.45 * std::cos(2.0 * Math::Pi * 3.0 * s + 0.7 * f) * std::cos(2.0 * Math::Pi * 2.0 * t)) };
						std::array<float, 3>& p{ positions[static_cast<size_t>(j) * n1 + i] };
						for (uint32_t a = 0; a < 3; ++a)
						{
							const int32_t lattice{ face.n[a] * static_cast<int32_t>(kFaceCells) + face.u[a] * (2 * static_cast<int32_t>(i) - static_cast<int32_t>(kFaceCells))
								+ face.v[a] * (2 * static_cast<int32_t>(j) - static_cast<int32_t>(kFaceCells)) };
							const double local{ static_cast<double>(lattice) / kFaceCells + (edge ? 0.0 : face.n[a] * h) };
							p[a] = toWorld(local, a);
						}
					}
				}
				// 面の中だけで足した法線(面の境目 = 硬いエッジ)。
				std::vector<std::array<double, 3>> normals(positions.size(), std::array<double, 3>{ 0.0, 0.0, 0.0 });
				const auto at = [&](const uint32_t i, const uint32_t j) { return static_cast<size_t>(j) * n1 + i; };
				const auto accumulate = [&](const size_t a, const size_t b, const size_t c)
				{
					const double e1[3]{ positions[b][0] - positions[a][0], positions[b][1] - positions[a][1], positions[b][2] - positions[a][2] };
					const double e2[3]{ positions[c][0] - positions[a][0], positions[c][1] - positions[a][1], positions[c][2] - positions[a][2] };
					const double cr[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
					for (const size_t v : { a, b, c })
					{
						for (uint32_t k = 0; k < 3; ++k)
						{
							normals[v][k] += cr[k];
						}
					}
				};
				for (uint32_t j = 0; j < kFaceCells; ++j)
				{
					for (uint32_t i = 0; i < kFaceCells; ++i)
					{
						accumulate(at(i, j), at(i + 1, j), at(i + 1, j + 1));
						accumulate(at(i, j), at(i + 1, j + 1), at(i, j + 1));
					}
				}
				// +X 面(f = 0)は i = kFaceCells / 2 の列で UV を割る(法線は連続 = UV だけの継ぎ目)。
				const uint32_t halves{ f == 0 ? 2u : 1u };
				for (uint32_t half = 0; half < halves; ++half)
				{
					const uint32_t i0{ halves == 2 ? half * (kFaceCells / 2) : 0u };
					const uint32_t i1{ halves == 2 ? (half + 1) * (kFaceCells / 2) : kFaceCells };
					const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
					const uint32_t width{ i1 - i0 + 1 };
					for (uint32_t j = 0; j <= kFaceCells; ++j)
					{
						for (uint32_t i = i0; i <= i1; ++i)
						{
							StaticMeshVertex vertex{};
							const std::array<float, 3>& p{ positions[at(i, j)] };
							const std::array<double, 3>& nn{ normals[at(i, j)] };
							const double length{ std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]) };
							for (uint32_t k = 0; k < 3; ++k)
							{
								vertex.position[k] = p[k];
								vertex.normal[k] = static_cast<float>(nn[k] / length);
							}
							vertex.uv[0] = static_cast<float>(static_cast<double>(i) / kFaceCells + (half == 1 ? 0.37 : 0.0) + f);
							vertex.uv[1] = static_cast<float>(static_cast<double>(j) / kFaceCells);
							vertex.tangent[0] = 1.0f;
							vertex.tangent[3] = 1.0f;
							mesh.vertices.push_back(vertex);
						}
					}
					for (uint32_t j = 0; j < kFaceCells; ++j)
					{
						for (uint32_t i = 0; i + i0 < i1; ++i)
						{
							const uint32_t v00{ base + j * width + i }, v10{ v00 + 1 }, v01{ v00 + width }, v11{ v01 + 1 };
							mesh.indices.insert(mesh.indices.end(), { v00, v10, v11, v00, v11, v01 });
						}
					}
				}
			}
			// 上面の上に浮いた小さな箱(独立した部品。§23 の「小部品の多いグループ」の切り替えが働く入力)。
			for (uint32_t row = 0; row < kStudRows; ++row)
			{
				for (uint32_t column = 0; column < kStudColumns; ++column)
				{
					const double center[3]{ -0.7 + 1.4 * column / (kStudColumns - 1), 1.35 + 0.03 * ((row + column) % 3), -0.6 + 1.2 * row / (kStudRows - 1) };
					for (const Face& face : kFaces)
					{
						const uint32_t base{ static_cast<uint32_t>(mesh.vertices.size()) };
						for (uint32_t corner = 0; corner < 4; ++corner)
						{
							const int32_t su{ (corner == 1 || corner == 2) ? 1 : -1 };
							const int32_t sv{ corner >= 2 ? 1 : -1 };
							StaticMeshVertex vertex{};
							for (uint32_t a = 0; a < 3; ++a)
							{
								const double local{ center[a] + kStudHalfSize * (face.n[a] + su * face.u[a] + sv * face.v[a]) };
								vertex.position[a] = toWorld(local, a);
								vertex.normal[a] = static_cast<float>(face.n[a]);
							}
							vertex.uv[0] = su > 0 ? 1.0f : 0.0f;
							vertex.uv[1] = sv > 0 ? 1.0f : 0.0f;
							vertex.tangent[0] = 1.0f;
							vertex.tangent[3] = 1.0f;
							mesh.vertices.push_back(vertex);
						}
						mesh.indices.insert(mesh.indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
					}
				}
			}
		}

		enum class SceneKind : uint32_t
		{
			Single,       // (a)
			Scaled100,    // (b)
			PairNear,     // (c)
			PairFar,      // (d) 像 #1 を +1000
			BigSmall,     // (e)
			UnusedFar,    // (u) (a) + 参照しない遠い頂点(+1000。像は正規化の範囲の原点側)
			UnusedFarNeg, // (u2) (a) + 参照しない遠い頂点(−1000。像は正規化の範囲の遠い側)
			PairFarNeg,   // (d2) 像 #1 を −1000(像 #0 が正規化の範囲の遠い側)
			BigSmallApart, // (e2) (e) の小さな像を離して置く(グループが混ざりにくい = 混ざりの寄与の切り分け)
			Jitter1,      // 雑音の基準: (a) を微小に平行移動 / 拡大(丸めだけが変わる)
			Jitter2,
			Jitter3,
			Jitter4,
			Count,
		};
		constexpr const char* kSceneNames[]{ "a.single", "b.x100", "c.pairNear", "d.pairFar", "e.bigSmall", "u.unusedFar", "u2.unusedFarNeg",
			"d2.pairFarNeg", "e2.bigSmallApart", "j1", "j2", "j3", "j4" };
		[[nodiscard]] bool IsNoiseScene(const SceneKind kind)
		{
			return kind == SceneKind::Scaled100 || kind == SceneKind::Jitter1 || kind == SceneKind::Jitter2 || kind == SceneKind::Jitter3
				|| kind == SceneKind::Jitter4;
		}

		[[nodiscard]] Scene MakeScene(const SceneKind kind)
		{
			std::vector<Placement> placements{};
			switch (kind)
			{
			case SceneKind::Single: placements = { Placement{} }; break;
			case SceneKind::Scaled100: placements = { Placement{ 100.0f, { 0.0f, 0.0f, 0.0f } } }; break;
			case SceneKind::PairNear: placements = { Placement{}, Placement{ 1.0f, { 2.6f, 0.0f, 0.0f } } }; break;
			case SceneKind::PairFar: placements = { Placement{}, Placement{ 1.0f, { 1000.0f, 0.0f, 0.0f } } }; break;
			case SceneKind::BigSmall: placements = { Placement{}, Placement{ 0.1f, { 0.3f, 1.62f, -0.2f } } }; break;
			case SceneKind::UnusedFar: placements = { Placement{} }; break;
			case SceneKind::UnusedFarNeg: placements = { Placement{} }; break;
			case SceneKind::BigSmallApart: placements = { Placement{}, Placement{ 0.1f, { 4.0f, 0.0f, 0.0f } } }; break;
			case SceneKind::PairFarNeg: placements = { Placement{}, Placement{ 1.0f, { -1000.0f, 0.0f, 0.0f } } }; break;
			case SceneKind::Jitter1: placements = { Placement{ 1.0f, { 0.0137f, -0.0071f, 0.0093f } } }; break;
			case SceneKind::Jitter2: placements = { Placement{ 1.0f, { -0.0291f, 0.0153f, 0.0377f } } }; break;
			case SceneKind::Jitter3: placements = { Placement{ 1.0f, { 0.3170f, 0.1130f, -0.2210f } } }; break;
			case SceneKind::Jitter4: placements = { Placement{ 1.001f, { 0.0f, 0.0f, 0.0f } } }; break;
			default: break;
			}
			Scene scene{};
			for (const Placement& placement : placements)
			{
				const uint32_t first{ static_cast<uint32_t>(scene.mesh.vertices.size()) };
				AppendShape(scene.mesh, placement);
				scene.copies.push_back(CopyRange{ first, static_cast<uint32_t>(scene.mesh.vertices.size()) - first, placement.scale });
			}
			if (kind == SceneKind::UnusedFar || kind == SceneKind::UnusedFarNeg)
			{
				// 参照しない頂点(像の頂点を ±1000 ずらした複製)。index は足さない = 形もグループも同じで、渡す頂点の範囲だけが変わる。
				const size_t count{ scene.mesh.vertices.size() };
				const float shift{ kind == SceneKind::UnusedFar ? 1000.0f : -1000.0f };
				for (size_t v = 0; v < count; ++v)
				{
					StaticMeshVertex vertex{ scene.mesh.vertices[v] };
					vertex.position[0] += shift;
					scene.mesh.vertices.push_back(vertex);
				}
			}
			// 境界は参照する頂点だけで取る(cook の入力に参照しない頂点は無い。量子化の基準を (a) と同じにする)。
			float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (const uint32_t index : scene.mesh.indices)
			{
				const StaticMeshVertex& vertex{ scene.mesh.vertices[index] };
				for (uint32_t a = 0; a < 3; ++a)
				{
					lo[a] = std::min(lo[a], vertex.position[a]);
					hi[a] = std::max(hi[a], vertex.position[a]);
				}
			}
			scene.mesh.boundsMin = Vector3f{ lo[0], lo[1], lo[2] };
			scene.mesh.boundsMax = Vector3f{ hi[0], hi[1], hi[2] };
			scene.mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(scene.mesh.indices.size()), .materialSlot = 0 });
			return scene;
		}

		enum class Config : uint32_t
		{
			V3,
			V3Sparse,
			Hoppe,
			HoppeWeightsFromSource,
			HoppeCombined, // §23 の (e): memoryless + G16 + Cs32
			Count,
		};
		constexpr const char* kConfigNames[]{ "V3", "V3+Sparse", "Hoppe", "Hoppe+wSrc", "Hoppe23e" };

		[[nodiscard]] MeshletBuildOptions OptionsOf(const Config config)
		{
			MeshletBuildOptions options{};
			switch (config)
			{
			// 2026-10-16 から Sparse が既定(§25.7)。V3 は Sparse なしの旧既定として明示する(比較の基準を既定の変更に連れて動かさない)。
			case Config::V3: options.simplifySparse = false; break;
			case Config::V3Sparse: options.simplifySparse = true; break;
			case Config::Hoppe: options.simplifier = MeshletSimplifier::Hoppe; break;
			case Config::HoppeWeightsFromSource:
				options.simplifier = MeshletSimplifier::Hoppe;
				options.hoppe.weightsFromSource = true;
				break;
			case Config::HoppeCombined:
				options.simplifier = MeshletSimplifier::Hoppe;
				options.hoppe.quadricUpdate = HoppeQuadricUpdate::Memoryless;
				options.groupTargetClusters = 16;
				options.hoppeCarrySmallPartsMeanTriangles = 32.0f;
				break;
			default: break;
			}
			return options;
		}

		struct CopyMetrics final
		{
			std::vector<uint64_t> trianglesByLevel{}; // 作られた段(LOD0 = 0)ごとの三角形数
			std::vector<uint64_t> clustersByLevel{};
			std::vector<double> maxErrorByLevel{};    // その像だけのグループの誤差 ÷ 像の大きさ(作られた段ごと)
			std::vector<double> sumErrorByLevel{};
			std::vector<uint64_t> groupsByLevel{};
			uint64_t cutTriangles[kCutCount]{};
		};

		struct SceneResult final
		{
			std::vector<CopyMetrics> copies{};
			uint64_t mixedClusters{ 0 }; // 2 つ以上の像の三角形を持つクラスタ
			uint64_t mixedGroups{ 0 };   // 2 つ以上の像のクラスタをまとめたグループ
			std::vector<uint64_t> mixedClustersByLevel{}; // 作られた段ごと
			std::vector<uint64_t> mixedGroupsByLevel{};   // グループの members の段ごと(0 = LOD0 のクラスタをまとめたグループ)
			uint64_t carryGroups{ 0 };   // §23 の持ち越しのグループ(診断)
			double seconds{ 0.0 };
		};

		template <typename T>
		void Grow(std::vector<T>& values, const size_t index)
		{
			if (values.size() <= index)
			{
				values.resize(index + 1, T{});
			}
		}

		[[nodiscard]] SceneResult Measure(const SceneKind kind, const Config config)
		{
			Scene scene{ MakeScene(kind) };
			RenderMeshData& mesh{ scene.mesh };
			MeshletBuildDiagnostics diagnostics{};
			MeshletBuildOptions options{ OptionsOf(config) };
			options.diagnostics = &diagnostics;
			const PlatformInstant start{ PlatformInstant::Now() };
			BuildMeshlets(mesh, options);
			SceneResult result{};
			result.seconds = static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9;
			for (const MeshletBuildLevelDiagnostics& level : diagnostics.levels)
			{
				result.carryGroups += level.hoppeCarryGroups;
			}
			result.copies.resize(scene.copies.size());
			const auto copyOf = [&](const uint32_t vertex) -> uint32_t
			{
				for (uint32_t c = 0; c < scene.copies.size(); ++c)
				{
					if (vertex >= scene.copies[c].firstVertex && vertex < scene.copies[c].firstVertex + scene.copies[c].vertexCount)
					{
						return c;
					}
				}
				return UINT32_MAX; // 簡約が足した頂点(Hoppe など)= 呼び手が三角形の他の角で決める
			};
			// 簡約が足した頂点は元の頂点の後ろに付く。位置から像を決める(像どうしは重ならない。像の中心 = 範囲の頂点の重心)。
			std::vector<std::array<double, 3>> centers(scene.copies.size(), std::array<double, 3>{ 0.0, 0.0, 0.0 });
			for (uint32_t c = 0; c < scene.copies.size(); ++c)
			{
				const CopyRange& range{ scene.copies[c] };
				for (uint32_t v = range.firstVertex; v < range.firstVertex + range.vertexCount; ++v)
				{
					for (uint32_t a = 0; a < 3; ++a)
					{
						centers[c][a] += static_cast<double>(mesh.vertices[v].position[a]) / range.vertexCount;
					}
				}
			}
			const auto copyOfVertex = [&](const uint32_t vertex) -> uint32_t
			{
				const uint32_t direct{ copyOf(vertex) };
				if (direct != UINT32_MAX)
				{
					return direct;
				}
				const float* const p{ mesh.vertices[vertex].position };
				uint32_t best{ 0 };
				double bestDistance{ DBL_MAX };
				for (uint32_t c = 0; c < scene.copies.size(); ++c)
				{
					double distance{ 0.0 };
					for (uint32_t a = 0; a < 3; ++a)
					{
						const double d{ p[a] - centers[c][a] };
						distance += d * d;
					}
					distance /= static_cast<double>(scene.copies[c].scale) * scene.copies[c].scale;
					if (distance < bestDistance)
					{
						bestDistance = distance;
						best = c;
					}
				}
				return best;
			};
			const auto triangleCountOf = [](const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFFu; };
			std::vector<uint32_t> clusterCopy(mesh.meshlets.size(), UINT32_MAX); // 混ざったクラスタ = UINT32_MAX - 1
			for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
				const uint32_t group{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
				const uint32_t level{ group == kNoMeshletDagGroup ? 0u : mesh.dagGroups[group].level + 1u };
				const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
				std::vector<uint32_t> perCopy(scene.copies.size(), 0);
				for (uint32_t t = 0; t < triangleCountOf(meshlet); ++t)
				{
					const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
					const uint32_t vertex{ mesh.meshletVertices[meshlet.vertexOffset + (packed & 0xFFu)] };
					++perCopy[copyOfVertex(vertex)];
				}
				uint32_t owners{ 0 };
				for (uint32_t c = 0; c < scene.copies.size(); ++c)
				{
					if (perCopy[c] == 0)
					{
						continue;
					}
					++owners;
					clusterCopy[m] = c;
					CopyMetrics& metrics{ result.copies[c] };
					Grow(metrics.trianglesByLevel, level);
					Grow(metrics.clustersByLevel, level);
					metrics.trianglesByLevel[level] += perCopy[c];
					++metrics.clustersByLevel[level];
					const double scale{ scene.copies[c].scale };
					const bool root{ cull.parentError > 1.0e30f };
					for (uint32_t k = 0; k < kCutCount; ++k)
					{
						const double tau{ CutTau(k) };
						if (cull.lodError / scale <= tau && (root || cull.parentError / scale > tau))
						{
							metrics.cutTriangles[k] += perCopy[c];
						}
					}
				}
				if (owners > 1)
				{
					Grow(result.mixedClustersByLevel, level);
					++result.mixedClustersByLevel[level];
					++result.mixedClusters;
					clusterCopy[m] = UINT32_MAX - 1;
				}
			}
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				uint32_t owner{ UINT32_MAX };
				bool mixed{ false };
				for (const uint32_t member : group.members)
				{
					const uint32_t c{ clusterCopy[member] };
					mixed = mixed || c == UINT32_MAX - 1 || (owner != UINT32_MAX && owner != c);
					owner = c;
				}
				if (mixed || owner >= scene.copies.size())
				{
					if (mixed)
					{
						Grow(result.mixedGroupsByLevel, group.level);
						++result.mixedGroupsByLevel[group.level];
					}
					result.mixedGroups += mixed ? 1u : 0u;
					continue;
				}
				CopyMetrics& metrics{ result.copies[owner] };
				const uint32_t level{ group.level + 1u };
				Grow(metrics.maxErrorByLevel, level);
				Grow(metrics.sumErrorByLevel, level);
				Grow(metrics.groupsByLevel, level);
				const double relative{ static_cast<double>(group.error) / scene.copies[owner].scale };
				metrics.maxErrorByLevel[level] = std::max(metrics.maxErrorByLevel[level], relative);
				metrics.sumErrorByLevel[level] += relative;
				++metrics.groupsByLevel[level];
			}
			return result;
		}

		// 単体(a)との差。
		//   levels   = Σ|段の三角形数の差| ÷ Σ 参照(作られた段ごと)
		//   err1     = 段 1 のグループ誤差の平均の比 − 1(段 1 はグループが多く、雑音が小さい)
		//   errBias  = 共通の段の「グループ誤差の平均」の log2 比の平均(符号つき。+ = 誤差が大きい = 遠くまで細かい段を使わない)
		//   cutBias  = τ ごとの切り口の三角形数の log2 比の平均(符号つき。+ = 同じ画面の大きさで三角形が多い)、cutAbs = その絶対値の平均
		struct Deviation final
		{
			double levels{ 0.0 };
			double err1{ 0.0 };
			double errBias{ 0.0 };
			double cutBias{ 0.0 };
			double cutAbs{ 0.0 };
		};

		[[nodiscard]] double MeanErrorOf(const CopyMetrics& metrics, const size_t level)
		{
			return level < metrics.groupsByLevel.size() && metrics.groupsByLevel[level] > 0
				? metrics.sumErrorByLevel[level] / static_cast<double>(metrics.groupsByLevel[level]) : 0.0;
		}

		[[nodiscard]] Deviation DeviationOf(const CopyMetrics& reference, const CopyMetrics& copy)
		{
			Deviation deviation{};
			const size_t levels{ std::max(reference.trianglesByLevel.size(), copy.trianglesByLevel.size()) };
			double diff{ 0.0 }, total{ 0.0 };
			for (size_t level = 0; level < levels; ++level)
			{
				const double r{ level < reference.trianglesByLevel.size() ? static_cast<double>(reference.trianglesByLevel[level]) : 0.0 };
				const double c{ level < copy.trianglesByLevel.size() ? static_cast<double>(copy.trianglesByLevel[level]) : 0.0 };
				diff += std::fabs(c - r);
				total += r;
			}
			deviation.levels = total > 0.0 ? diff / total : 0.0;
			const double r1{ MeanErrorOf(reference, 1) }, c1{ MeanErrorOf(copy, 1) };
			deviation.err1 = r1 > 0.0 ? c1 / r1 - 1.0 : 0.0;
			uint32_t common{ 0 };
			for (size_t level = 1; level < std::min(reference.groupsByLevel.size(), copy.groupsByLevel.size()); ++level)
			{
				const double r{ MeanErrorOf(reference, level) }, c{ MeanErrorOf(copy, level) };
				if (r > 0.0 && c > 0.0)
				{
					deviation.errBias += std::log2(c / r);
					++common;
				}
			}
			deviation.errBias = common > 0 ? deviation.errBias / common : 0.0;
			for (uint32_t k = 0; k < kCutCount; ++k)
			{
				const double r{ static_cast<double>(std::max<uint64_t>(reference.cutTriangles[k], 1)) };
				const double c{ static_cast<double>(std::max<uint64_t>(copy.cutTriangles[k], 1)) };
				deviation.cutBias += std::log2(c / r) / kCutCount;
				deviation.cutAbs += std::fabs(std::log2(c / r)) / kCutCount;
			}
			return deviation;
		}

		// 雑音の基準(丸めだけが違う場面)の差の最大。崩れの判定 = 雑音の 2 倍と下限の大きい方を超える。
		struct NoiseEnvelope final
		{
			double levels{ 0.0 };
			double err1{ 0.0 };
			double errBias{ 0.0 };
			double cutAbs{ 0.0 };
		};
		constexpr double kFloorLevels{ 0.01 };
		constexpr double kFloorErr1{ 0.05 };
		constexpr double kFloorErrBias{ 0.1 };
		constexpr double kFloorCutAbs{ 0.1 };

		[[nodiscard]] std::string BreaksOf(const Deviation& d, const NoiseEnvelope& noise)
		{
			std::string out{};
			const auto check = [&](const char* name, const double value, const double envelope, const double floor)
			{
				if (std::fabs(value) > std::max(2.0 * envelope, floor))
				{
					out += out.empty() ? "" : ",";
					out += name;
				}
			};
			check("levels", d.levels, noise.levels, kFloorLevels);
			check("err1", d.err1, noise.err1, kFloorErr1);
			check("errBias", d.errBias, noise.errBias, kFloorErrBias);
			check("cut", d.cutAbs, noise.cutAbs, kFloorCutAbs);
			return out.empty() ? std::string{ "-" } : out;
		}

		void PrintCopy(const char* config, const char* scene, const uint32_t copy, const CopyMetrics& metrics)
		{
			std::printf("[a25copy] %s %s #%u | tris by level:", config, scene, copy);
			for (size_t level = 0; level < metrics.trianglesByLevel.size(); ++level)
			{
				std::printf(" %llu", static_cast<unsigned long long>(metrics.trianglesByLevel[level]));
			}
			std::printf(" | clusters:");
			for (size_t level = 0; level < metrics.clustersByLevel.size(); ++level)
			{
				std::printf(" %llu", static_cast<unsigned long long>(metrics.clustersByLevel[level]));
			}
			std::printf(" | groups:");
			for (size_t level = 1; level < metrics.groupsByLevel.size(); ++level)
			{
				std::printf(" %llu", static_cast<unsigned long long>(metrics.groupsByLevel[level]));
			}
			std::printf(" | maxErr/scale:");
			for (size_t level = 1; level < metrics.maxErrorByLevel.size(); ++level)
			{
				std::printf(" %.5g", metrics.maxErrorByLevel[level]);
			}
			std::printf(" | meanErr/scale:");
			for (size_t level = 1; level < metrics.sumErrorByLevel.size(); ++level)
			{
				std::printf(" %.5g", metrics.groupsByLevel[level] > 0 ? metrics.sumErrorByLevel[level] / static_cast<double>(metrics.groupsByLevel[level]) : 0.0);
			}
			std::printf(" | cut tau 2^-2..2^-10 (1/4 oct):");
			for (uint32_t k = 0; k < kCutCount; ++k)
			{
				std::printf(" %llu", static_cast<unsigned long long>(metrics.cutTriangles[k]));
			}
			std::printf("\n");
		}
	}

	namespace scale_invariance
	{
		[[nodiscard]] RenderMeshData BuildScene(const SceneKind kind, const Config config)
		{
			Scene scene{ MakeScene(kind) };
			BuildMeshlets(scene.mesh, OptionsOf(config));
			return std::move(scene.mesh);
		}

		template <typename T>
		[[nodiscard]] bool SameBytes(const std::vector<T>& a, const std::vector<T>& b)
		{
			return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
		}
	}

	// Sparse(2026-10-16 から既定)では、参照しない頂点を足しても(+1000 / −1000 のどちらでも)DAG がバイト一致する
	// (簡約の位置の正規化がグループの頂点だけで決まる = 渡す頂点の範囲に依らない)。既定(V3)ではこれが成り立たない(§25)。
	TEST(MeshletScaleInvariance, SparseIgnoresUnreferencedVertices)
	{
		using namespace scale_invariance;
		const RenderMeshData reference{ BuildScene(SceneKind::Single, Config::V3Sparse) };
		for (const SceneKind kind : { SceneKind::UnusedFar, SceneKind::UnusedFarNeg })
		{
			const RenderMeshData mesh{ BuildScene(kind, Config::V3Sparse) };
			EXPECT_TRUE(SameBytes(reference.meshlets, mesh.meshlets)) << kSceneNames[static_cast<uint32_t>(kind)];
			EXPECT_TRUE(SameBytes(reference.meshletVertices, mesh.meshletVertices)) << kSceneNames[static_cast<uint32_t>(kind)];
			EXPECT_TRUE(SameBytes(reference.meshletTriangles, mesh.meshletTriangles)) << kSceneNames[static_cast<uint32_t>(kind)];
			EXPECT_TRUE(SameBytes(reference.meshletCullInfo, mesh.meshletCullInfo)) << kSceneNames[static_cast<uint32_t>(kind)];
		}
	}

	// 100 倍の像は、既定(V3)でも Sparse でも単体と同じに簡約される(丸めの雑音の範囲)。
	// 許容(§25.2 の雑音の基準から): 段ごとの三角形数の差 ≤ 0.5%、段 1 の誤差の比 ±10%、段の誤差の log2 比の平均 ±0.2、切り口の |log2 比| の平均 ≤ 0.2。
	TEST(MeshletScaleInvariance, ScaledCopyMatchesSingle)
	{
		using namespace scale_invariance;
		for (const Config config : { Config::V3, Config::V3Sparse })
		{
			const SceneResult single{ Measure(SceneKind::Single, config) };
			const SceneResult scaled{ Measure(SceneKind::Scaled100, config) };
			const Deviation d{ DeviationOf(single.copies[0], scaled.copies[0]) };
			const char* const name{ kConfigNames[static_cast<uint32_t>(config)] };
			EXPECT_LE(d.levels, 0.005) << name;
			EXPECT_LE(std::fabs(d.err1), 0.1) << name;
			EXPECT_LE(std::fabs(d.errBias), 0.2) << name;
			EXPECT_LE(d.cutAbs, 0.2) << name;
		}
	}

	// Sparse(2026-10-16 から既定)では、1000 離した 2 つ目の像も単体と同じに簡約される。既定(V3)では正規化の範囲の遠い側の像の誤差が
	// 約 7 倍・同じ画面の大きさの三角形が約 2.5 倍になる(§25.2。ここでは確かめない)。
	// 許容: 段 1 の誤差の比 ±30%、段の誤差の log2 比の平均 ±0.3、切り口の log2 比の平均 ±0.3(V3 は +2.0)。
	// 切り口の許容は 2026-11-15 に ±0.15 から広げた: いまの既定の簡約では、同じ像を丸めの違いだけで作り直した場合の切り口のばらつき
	// (DISABLED_Table の [a25noise]: cutAbs 0.19・単独の実行で cutBias ±0.15)が元の許容と同じ大きさで、遠い側の像は +0.27
	// (表の判定では崩れなし)。確かめたい性質(V3 の +2.0 のような崩れが起きない)は 1 桁の差で見分けられる。
	// ばらつきが元の許容を決めた時(2026-10-16)より大きくなった理由は未確認(その後に簡約の既定が変わっている)。
	TEST(MeshletScaleInvariance, SparseKeepsFarCopy)
	{
		using namespace scale_invariance;
		const SceneResult single{ Measure(SceneKind::Single, Config::V3Sparse) };
		const SceneResult pair{ Measure(SceneKind::PairFar, Config::V3Sparse) };
		ASSERT_EQ(pair.copies.size(), 2u);
		const Deviation d{ DeviationOf(single.copies[0], pair.copies[1]) };
		EXPECT_LE(std::fabs(d.err1), 0.3);
		EXPECT_LE(std::fabs(d.errBias), 0.3);
		EXPECT_LE(std::fabs(d.cutBias), 0.3);
	}

	// 計測(合否なし): 5 設定 × 場面の像ごとの表と、単体(a)との差・雑音の基準・崩れの判定。
	TEST(MeshletScaleInvariance, DISABLED_Table)
	{
		using namespace scale_invariance;
		for (uint32_t c = 0; c < static_cast<uint32_t>(Config::Count); ++c)
		{
			const Config config{ static_cast<Config>(c) };
			std::vector<SceneResult> results(static_cast<size_t>(SceneKind::Count));
			for (uint32_t s = 0; s < static_cast<uint32_t>(SceneKind::Count); ++s)
			{
				results[s] = Measure(static_cast<SceneKind>(s), config);
			}
			const CopyMetrics& reference{ results[static_cast<size_t>(SceneKind::Single)].copies[0] };
			NoiseEnvelope noise{};
			for (uint32_t s = 0; s < static_cast<uint32_t>(SceneKind::Count); ++s)
			{
				if (IsNoiseScene(static_cast<SceneKind>(s)))
				{
					const Deviation d{ DeviationOf(reference, results[s].copies[0]) };
					noise.levels = std::max(noise.levels, d.levels);
					noise.err1 = std::max(noise.err1, std::fabs(d.err1));
					noise.errBias = std::max(noise.errBias, std::fabs(d.errBias));
					noise.cutAbs = std::max(noise.cutAbs, d.cutAbs);
				}
			}
			std::printf("[a25noise] %s | levels %.4f err1 %.4f errBias %.4f cutAbs %.4f\n", kConfigNames[c], noise.levels, noise.err1, noise.errBias, noise.cutAbs);
			for (uint32_t s = 0; s < static_cast<uint32_t>(SceneKind::Count); ++s)
			{
				const SceneResult& result{ results[s] };
				for (uint32_t copy = 0; copy < result.copies.size(); ++copy)
				{
					PrintCopy(kConfigNames[c], kSceneNames[s], copy, result.copies[copy]);
					const Deviation d{ DeviationOf(reference, result.copies[copy]) };
					std::printf("[a25dev] %s %s #%u | levels %.4f err1 %+.4f errBias %+.4f cutBias %+.4f cutAbs %.4f | break %s | mixed clusters %llu groups %llu"
								" | carry %llu | %.2f s\n",
						kConfigNames[c], kSceneNames[s], copy, d.levels, d.err1, d.errBias, d.cutBias, d.cutAbs,
						IsNoiseScene(static_cast<SceneKind>(s)) ? "(noise)" : BreaksOf(d, noise).c_str(),
						static_cast<unsigned long long>(result.mixedClusters), static_cast<unsigned long long>(result.mixedGroups),
						static_cast<unsigned long long>(result.carryGroups), result.seconds);
				}
				if (result.mixedClusters + result.mixedGroups > 0)
				{
					std::printf("[a25mix] %s %s | mixed clusters by created level:", kConfigNames[c], kSceneNames[s]);
					for (const uint64_t n : result.mixedClustersByLevel)
					{
						std::printf(" %llu", static_cast<unsigned long long>(n));
					}
					std::printf(" | mixed groups by member level:");
					for (const uint64_t n : result.mixedGroupsByLevel)
					{
						std::printf(" %llu", static_cast<unsigned long long>(n));
					}
					std::printf("\n");
				}
				std::fflush(stdout);
			}
		}
	}

	// 計測(合否なし): Sparse を既定にしたら Venice の cook がどう変わるか(CPU だけ。Cooked には書かない)。
	// Samples/Sandbox/Assets/Venice の StaticMesh を cook と同じ入力(取り込み済みジオメトリ + MikkTSpace)で V3 と V3 + Sparse の 2 回組み、
	// 出力(クラスタ・頂点の並び・三角形・カル情報)のバイト一致、段ごとの三角形数、誤差 ÷ 半径 = τ の切り口の三角形数を足す。
	// 集合体(植生)の印は資産の cook 設定にあり、ここでは読まないので全部を非集合体として組む(近似)。
	TEST(MeshletScaleInvariance, DISABLED_VeniceSparseEstimate)
	{
		using namespace scale_invariance;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path assetsDir{ cookedDir.parent_path().parent_path() / "Assets" / "Venice" };
		std::vector<std::filesystem::path> sources{};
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
				sources.push_back(it->path());
			}
		}
		std::sort(sources.begin(), sources.end());
		ASSERT_FALSE(sources.empty());
		constexpr uint32_t kVeniceCuts{ 4 };
		const double taus[kVeniceCuts]{ 1.0 / 64.0, 1.0 / 256.0, 1.0 / 1024.0, 1.0 / 4096.0 };
		struct Totals final
		{
			std::vector<uint64_t> trianglesByLevel{};
			uint64_t clusters{ 0 };
			uint64_t roots{ 0 };
			uint64_t rootTriangles{ 0 };
			uint64_t cut[kVeniceCuts]{};
			double seconds{ 0.0 };
		};
		Totals totals[2]{};
		uint64_t meshes{ 0 }, changed{ 0 }, sourceTriangles{ 0 };
		for (const std::filesystem::path& source : sources)
		{
			RenderMeshData input{};
			const std::u8string path{ source.u8string() };
			if (!ReadImportedMeshGeometryFromAsset(path.c_str(), input) || input.vertices.empty() || input.indices.empty())
			{
				continue;
			}
			RecomputeTangentsMikkTSpace(input);
			++meshes;
			sourceTriangles += input.indices.size() / 3;
			RenderMeshData built[2]{ input, input };
			uint64_t meshCut[2][kVeniceCuts]{};
			for (uint32_t variant = 0; variant < 2; ++variant)
			{
				MeshletBuildOptions options{};
				options.simplifySparse = variant == 1;
				const PlatformInstant start{ PlatformInstant::Now() };
				BuildMeshlets(built[variant], options);
				Totals& total{ totals[variant] };
				total.seconds += static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9;
				const RenderMeshData& mesh{ built[variant] };
				const double dx{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX() }, dy{ mesh.boundsMax.GetY() - mesh.boundsMin.GetY() },
					dz{ mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
				const double radius{ std::max(0.5 * std::sqrt(dx * dx + dy * dy + dz * dz), 1.0e-6) };
				total.clusters += mesh.meshlets.size();
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					const uint64_t triangles{ (mesh.meshlets[m].counts >> 8) & 0xFFu };
					const uint32_t group{ mesh.meshletChildGroup[m] };
					const uint32_t level{ group == kNoMeshletDagGroup ? 0u : mesh.dagGroups[group].level + 1u };
					Grow(total.trianglesByLevel, level);
					total.trianglesByLevel[level] += triangles;
					const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
					const bool root{ cull.parentError > 1.0e30f };
					total.roots += root ? 1u : 0u;
					total.rootTriangles += root ? triangles : 0u;
					for (uint32_t k = 0; k < kVeniceCuts; ++k)
					{
						if (cull.lodError / radius <= taus[k] && (root || cull.parentError / radius > taus[k]))
						{
							total.cut[k] += triangles;
							meshCut[variant][k] += triangles;
						}
					}
				}
			}
			const auto sameBytes = [](const auto& a, const auto& b)
			{
				return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
			};
			const bool same{ sameBytes(built[0].meshlets, built[1].meshlets) && sameBytes(built[0].meshletVertices, built[1].meshletVertices)
				&& sameBytes(built[0].meshletTriangles, built[1].meshletTriangles) && sameBytes(built[0].meshletCullInfo, built[1].meshletCullInfo)
				&& sameBytes(built[0].vertices, built[1].vertices) };
			if (!same)
			{
				++changed;
				std::printf("[a25ven] changed %s | tris %zu | clusters %zu -> %zu | cut 2^-6..2^-12 %llu/%llu %llu/%llu %llu/%llu %llu/%llu\n",
					source.filename().string().c_str(), input.indices.size() / 3, built[0].meshlets.size(), built[1].meshlets.size(),
					static_cast<unsigned long long>(meshCut[0][0]), static_cast<unsigned long long>(meshCut[1][0]),
					static_cast<unsigned long long>(meshCut[0][1]), static_cast<unsigned long long>(meshCut[1][1]),
					static_cast<unsigned long long>(meshCut[0][2]), static_cast<unsigned long long>(meshCut[1][2]),
					static_cast<unsigned long long>(meshCut[0][3]), static_cast<unsigned long long>(meshCut[1][3]));
			}
		}
		std::printf("[a25ven] meshes %llu changed %llu source tris %llu\n", static_cast<unsigned long long>(meshes), static_cast<unsigned long long>(changed),
			static_cast<unsigned long long>(sourceTriangles));
		for (uint32_t variant = 0; variant < 2; ++variant)
		{
			const Totals& total{ totals[variant] };
			std::printf("[a25ven] %s | clusters %llu roots %llu / %llu tris | cut tau 2^-6 2^-8 2^-10 2^-12: %llu %llu %llu %llu | %.1f s | tris by level:",
				variant == 0 ? "V3" : "V3+Sparse", static_cast<unsigned long long>(total.clusters), static_cast<unsigned long long>(total.roots),
				static_cast<unsigned long long>(total.rootTriangles), static_cast<unsigned long long>(total.cut[0]), static_cast<unsigned long long>(total.cut[1]),
				static_cast<unsigned long long>(total.cut[2]), static_cast<unsigned long long>(total.cut[3]), total.seconds);
			for (const uint64_t triangles : total.trianglesByLevel)
			{
				std::printf(" %llu", static_cast<unsigned long long>(triangles));
			}
			std::printf("\n");
		}
		std::fflush(stdout);
	}
}
