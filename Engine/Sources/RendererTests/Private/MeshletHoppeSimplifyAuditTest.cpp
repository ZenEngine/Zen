#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include "MeshletAuditSources.h" // SourceAssets / LoadCookInput の宣言(定義はこのファイル)
#include "../../MeshCook/Private/AttributeResolve.h" // §50 の法線の取り直し・§51 の Refit(MeshCook は全構成で静的ライブラリ)
#include <ZnMeshCook/HoppeSimplify.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnAsset/AssetFile.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END
#include <gtest/gtest.h>
// 計測用(段 1 のピーク作業セット): K32GetProcessMemoryInfo(kernel32。psapi.lib を要求しない)。min/max のマクロは出さない。
#define PSAPI_VERSION 2
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
ZEN_THIRD_PARTY_INCLUDES_START
#include <windows.h>
#include <psapi.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <vector>

// ウェッジごとの属性二次形式の簡約(MeshletCookQuality.md §19)の計測(合否なし・opt-in):
//   (1) DISABLED_SeamBreakdown: 同じ位置の頂点が割れている理由(UV0 / 法線 / 接線 / 色 / UV1)を数える(cook と同じく MikkTSpace で接線を作り直した後)。
//   (2) DISABLED_SingleSimplifyCompare: Samples/Sandbox/Saved/MeshletHoppeRequest.txt の各行「<guid> <三角形数> <名前> [<変種,...>]」について、
//       メッシュ全体を 1 回で目標の三角形数まで簡約し(meshoptimizer の現設定 / 頂点を動かす meshoptimizer / 新しい簡約器の変種)、
//       Samples/Sandbox/Saved/a19one_<名前>_<変種>.obj(位置・法線)に書く。品質の指標は scratchpad の Python(§17・§18 と同じ)。
// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletHoppeAudit.*
namespace zen::test
{
	namespace
	{
		// 平面四角形の角 0 だけを動かせる入力。中心を右上へ寄せ、角 0 を隣へ潰しても残りの面が裏返らないようにする。
		[[nodiscard]] RenderMeshData MakeBoundaryErrorFan(const float scale)
		{
			constexpr std::array<std::array<float, 2>, 5> points{
				std::array<float, 2>{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }, { 0.75f, 0.75f }
			};
			RenderMeshData mesh{};
			for (const auto& p : points)
			{
				StaticMeshVertex v{};
				v.position[0] = scale * p[0];
				v.position[1] = scale * p[1];
				v.normal[2] = 1.0f;
				v.tangent[0] = v.tangent[3] = 1.0f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4 };
			return mesh;
		}

		[[nodiscard]] bool ReferencesPosition(const RenderMeshData& mesh, const std::vector<uint32_t>& indices,
			const std::array<float, 3>& p)
		{
			return std::any_of(indices.begin(), indices.end(), [&](const uint32_t i)
			{
				const StaticMeshVertex& v{ mesh.vertices[i] };
				return v.position[0] == p[0] && v.position[1] == p[1] && v.position[2] == p[2];
			});
		}
	}

	namespace hoppe_audit
	{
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

		// 元の資産(Samples/Sandbox/Assets の StaticMesh)を GUID で引く表。
		[[nodiscard]] std::map<std::string, std::filesystem::path> SourceAssets(const std::filesystem::path& cookedDir)
		{
			std::map<std::string, std::filesystem::path> out{};
			const std::filesystem::path assetsDir{ cookedDir.parent_path().parent_path() / "Assets" };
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
					out[GuidHexOf(it->path())] = it->path();
				}
			}
			return out;
		}

		// cook ホストと同じ入力: 取り込み済みジオメトリ + MikkTSpace の接線の作り直し(既定 useImportedTangents = 0)。
		[[nodiscard]] bool LoadCookInput(const std::filesystem::path& source, RenderMeshData& mesh)
		{
			const std::u8string path{ source.u8string() };
			if (!ReadImportedMeshGeometryFromAsset(path.c_str(), mesh) || mesh.vertices.empty() || mesh.indices.empty())
			{
				return false;
			}
			RecomputeTangentsMikkTSpace(mesh);
			return true;
		}

		// 位置の代表(座標のビット列が同じ = 同じ代表。meshopt_generatePositionRemap と同じ同一視)。
		[[nodiscard]] std::vector<uint32_t> PositionRemapOf(const RenderMeshData& mesh)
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

		// サブメッシュ境界(2 つ以上のサブメッシュが使う位置)の頂点を Lock(BuildMeshlets の permanentLock と同じ)。
		[[nodiscard]] std::vector<unsigned char> SubmeshBorderLock(const RenderMeshData& mesh, const std::vector<uint32_t>& remap)
		{
			std::vector<uint32_t> firstSubmesh(mesh.vertices.size(), UINT32_MAX);
			std::vector<unsigned char> shared(mesh.vertices.size(), 0);
			for (uint32_t s = 0; s < mesh.subMeshes.size(); ++s)
			{
				const StaticMeshSubMesh& sub{ mesh.subMeshes[s] };
				for (uint32_t i = sub.firstIndex; i < sub.firstIndex + sub.indexCount; ++i)
				{
					const uint32_t c{ remap[mesh.indices[i]] };
					if (firstSubmesh[c] == UINT32_MAX)
					{
						firstSubmesh[c] = s;
					}
					else if (firstSubmesh[c] != s)
					{
						shared[c] = 1;
					}
				}
			}
			std::vector<unsigned char> lock(mesh.vertices.size(), 0);
			for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
			{
				lock[v] = shared[remap[v]] != 0 ? static_cast<unsigned char>(meshopt_SimplifyVertex_Lock) : static_cast<unsigned char>(0);
			}
			return lock;
		}

		void WriteObj(const std::filesystem::path& path, const RenderMeshData& mesh, const std::vector<uint32_t>& cut)
		{
			std::vector<uint32_t> unique{ cut };
			std::sort(unique.begin(), unique.end());
			unique.erase(std::unique(unique.begin(), unique.end()), unique.end());
			std::ofstream obj{ path };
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
		}

		// 位置でつながった部品を、半径(重心からの最大距離)の小さい順に消して targetIndexCount 以下にする(BuildMeshlets の PruneFreeComponents と
		// 同じ考え方の計測用の簡易版)。消した部品の数を返す。
		[[nodiscard]] uint32_t PruneSmallestComponents(const RenderMeshData& mesh, const std::vector<uint32_t>& remap, const size_t targetIndexCount,
			std::vector<uint32_t>& indices)
		{
			std::unordered_map<uint32_t, uint32_t> parent{};
			const auto find = [&](uint32_t x)
			{
				while (parent[x] != x)
				{
					x = parent[x];
				}
				return x;
			};
			for (const uint32_t v : indices)
			{
				parent.emplace(remap[v], remap[v]);
			}
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				for (uint32_t k = 1; k < 3; ++k)
				{
					const uint32_t a{ find(remap[indices[t]]) };
					const uint32_t b{ find(remap[indices[t + k]]) };
					if (a != b)
					{
						parent[std::max(a, b)] = std::min(a, b);
					}
				}
			}
			struct Component final
			{
				double sum[3]{ 0.0, 0.0, 0.0 };
				double count{ 0.0 };
				double radius{ 0.0 };
				uint32_t triangles{ 0 };
				uint32_t root{ 0 };
			};
			std::map<uint32_t, Component> components{};
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				Component& c{ components[find(remap[indices[t]])] };
				++c.triangles;
				for (uint32_t k = 0; k < 3; ++k)
				{
					for (uint32_t i = 0; i < 3; ++i)
					{
						c.sum[i] += mesh.vertices[indices[t + k]].position[i];
					}
					c.count += 1.0;
				}
			}
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				const uint32_t root{ find(remap[indices[t]]) };
				Component& c{ components[root] };
				c.root = root;
				for (uint32_t k = 0; k < 3; ++k)
				{
					double d2{ 0.0 };
					for (uint32_t i = 0; i < 3; ++i)
					{
						const double d{ mesh.vertices[indices[t + k]].position[i] - c.sum[i] / c.count };
						d2 += d * d;
					}
					c.radius = std::max(c.radius, std::sqrt(d2));
				}
			}
			std::vector<Component> order{};
			for (const auto& [root, c] : components)
			{
				order.push_back(c);
			}
			std::sort(order.begin(), order.end(), [](const Component& a, const Component& b) { return std::tie(a.radius, a.root) < std::tie(b.radius, b.root); });
			std::set<uint32_t> removed{};
			size_t remaining{ indices.size() };
			for (const Component& c : order)
			{
				if (remaining <= targetIndexCount || c.triangles * 3 >= remaining)
				{
					break;
				}
				removed.insert(c.root);
				remaining -= c.triangles * 3;
			}
			std::vector<uint32_t> kept{};
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				if (removed.count(find(remap[indices[t]])) == 0)
				{
					kept.insert(kept.end(), indices.begin() + static_cast<std::ptrdiff_t>(t), indices.begin() + static_cast<std::ptrdiff_t>(t + 3));
				}
			}
			indices = std::move(kept);
			return static_cast<uint32_t>(removed.size());
		}

		[[nodiscard]] size_t UniqueCount(const std::vector<uint32_t>& indices)
		{
			std::vector<uint32_t> unique{ indices };
			std::sort(unique.begin(), unique.end());
			return static_cast<size_t>(std::unique(unique.begin(), unique.end()) - unique.begin());
		}

		// 変種の名前から新しい簡約器の設定を読む: "H" に続けて "_" 区切りの <鍵><値>(n = 法線、u = UV0、c = 色、b = 縁の拘束の重み、
		// h = 硬いエッジの度、v = 体積 0/1、p = 最適な位置の候補 0/1、r = 優先度を面積で割る 0/1、s = 法線の共有 0/1、k = 部品の削除 0/1、b = 開いた縁と不連続線の拘束の重み、e = 不連続線だけの重み(b の後に書く)、N = 法線を解く 0/1、d = 法線の回転の上限の度、l = リンク条件 0/1)。例 "H_p1_n1_u1_h45_v1"。
		[[nodiscard]] HoppeSimplifySettings ParseHoppeVariant(const std::string& name)
		{
			HoppeSimplifySettings settings{};
			std::istringstream parts{ name };
			std::string part{};
			while (std::getline(parts, part, '_'))
			{
				if (part.size() < 2 || part == "H")
				{
					continue;
				}
				const float value{ std::stof(part.substr(1)) };
				switch (part[0])
				{
				case 'n': settings.normalScale = value; break;
				case 'u': settings.uvScale = value; settings.uv1Scale = value; break;
				case 'c': settings.colorScale = value; break;
				case 'b': settings.boundaryWeight = value; settings.seamWeight = value; break;
				case 'h': settings.hardEdgeDegrees = value; break;
				case 'v': settings.preserveVolume = value != 0.0f; break;
				case 'p': settings.optimalPlacement = value != 0.0f; break;
				case 'r': settings.normalizedPriority = value != 0.0f; break;
				case 's': settings.shareNormals = value != 0.0f; break;
				case 'k': settings.allowPartRemoval = value != 0.0f; break;
				case 'e': settings.seamWeight = value; break;
				case 'N': settings.solveNormals = value != 0.0f; break;
				case 'd': settings.maxNormalDeviationDegrees = value; break;
				case 'l': settings.linkCondition = value != 0.0f; break;
				case 'm': settings.lockNonManifold = value != 0.0f; break;
				case 'x': settings.relaxTopologyWhenStalled = value != 0.0f; break;
				// §21: w = 属性の重みを LOD0 全体から 1 回決める 0/1、q = 二次形式の更新方式(0 = 段で作り直す / 1 = 持ち越す / 2 = memoryless)。
				case 'w': settings.weightsFromSource = value != 0.0f; break;
				// §38: E = 拘束を返す誤差へ入れる方式(0 = 入れない / 1 = 重み付き = 既定 / 2 = 重みなし)。
				case 'E': settings.constraintError = value >= 2.0f ? HoppeConstraintError::Unweighted : (value >= 1.0f ? HoppeConstraintError::Weighted : HoppeConstraintError::None); break;
				// §39: A = 返す誤差の属性の項の係数 k(reportedAttributeScale)。
				case 'A': settings.reportedAttributeScale = value; break;
				// §40: M = 法線・色の重みの尺度(0 = 平均辺長 / 1 = グループの平均面積をそろえる)、a = そろえる平均面積 A0。
				case 'M': settings.scaleNormalization = value >= 1.0f ? HoppeScaleNormalization::GroupMeanArea : HoppeScaleNormalization::MeanEdge; break;
				case 'a': settings.groupMeanArea = value; break;
				// §41: C = 資産ごとの係数(0 = なし / 1 = 返す誤差全体 × √r / 2 = 属性の項 × r。r = LOD0 の面積の中央値 ÷ 平均)。
				case 'C': settings.errorCalibration = value >= 2.0f ? HoppeErrorCalibration::SpreadAttribute : (value >= 1.0f ? HoppeErrorCalibration::SpreadTotal : HoppeErrorCalibration::None); break;
				case 'q': settings.quadricUpdate = value >= 2.0f ? HoppeQuadricUpdate::Memoryless : (value >= 1.0f ? HoppeQuadricUpdate::Carry : HoppeQuadricUpdate::Rebuild); break;
				default: break;
				}
			}
			return settings;
		}
	}

	// 面の二次誤差が 0 の平面でも、外周・継ぎ目を曲げた誤差は消えない。重みを 0 にする指定はそのまま尊重する。
	TEST(MeshletSimplifierBoundaryTest, HoppeReportsBoundaryAndSeamErrorAtEveryScale)
	{
		for (const HoppeQuadricUpdate update : { HoppeQuadricUpdate::Rebuild, HoppeQuadricUpdate::Carry, HoppeQuadricUpdate::Memoryless })
		{
			for (const bool seam : { false, true })
			{
				for (const float scale : { 0.25f, 1.0f, 4.0f })
				{
					for (const float constraintWeight : { 0.0f, 4.0f, 16.0f })
					{
						SCOPED_TRACE(::testing::Message() << "update=" << static_cast<uint32_t>(update) << " seam=" << seam
							<< " scale=" << scale << " weight=" << constraintWeight);
						RenderMeshData mesh{ MakeBoundaryErrorFan(scale) };
						if (seam)
						{
							// 角 0 の片側だけ UV を分ける。辺 0--4 の両側に拘束ができ、開いた縁の拘束とは別に検証できる。
							StaticMeshVertex duplicate{ mesh.vertices[0] };
							duplicate.uv[0] = 1.0f;
							mesh.vertices.push_back(duplicate);
							mesh.indices[10] = 5;
						}
						std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
						std::vector<unsigned char> lock(mesh.vertices.size(), meshopt_SimplifyVertex_Lock);
						lock[0] = 0;
						if (seam)
						{
							lock[5] = 0;
						}
						HoppeSimplifySettings settings{};
						settings.normalScale = settings.uvScale = settings.colorScale = settings.uv1Scale = 0.0f;
						settings.boundaryWeight = seam ? 0.0f : constraintWeight;
						settings.seamWeight = seam ? constraintWeight : 0.0f;
						settings.allowPartRemoval = false;
						settings.relaxTopologyWhenStalled = false;
						settings.quadricUpdate = update;
						settings.constraintError = HoppeConstraintError::Weighted; // 下の期待値は Weighted の式(§38)
						HoppeQuadricStore store{};
						if (update == HoppeQuadricUpdate::Carry)
						{
							store.Initialize(mesh, remap, lock, mesh.indices, settings);
						}
						const HoppeSimplifyResult result{ SimplifyHoppe(mesh, remap, lock, mesh.indices, settings, 9,
							update == HoppeQuadricUpdate::Carry ? &store : nullptr) };
						ASSERT_EQ(result.indices.size(), 9u);
						// Unweighted(§38・§39 から Hoppe の既定)= 拘束の重みの和で割る: 重みの倍率に依らず、重み 0 なら 0。
						{
							RenderMeshData meshU{ MakeBoundaryErrorFan(scale) };
							if (seam)
							{
								StaticMeshVertex duplicate{ meshU.vertices[0] };
								duplicate.uv[0] = 1.0f;
								meshU.vertices.push_back(duplicate);
								meshU.indices[10] = 5;
							}
							HoppeSimplifySettings settingsU{ settings };
							settingsU.constraintError = HoppeConstraintError::Unweighted;
							HoppeQuadricStore storeU{};
							if (update == HoppeQuadricUpdate::Carry)
							{
								storeU.Initialize(meshU, remap, lock, meshU.indices, settingsU);
							}
							const HoppeSimplifyResult resultU{ SimplifyHoppe(meshU, remap, lock, meshU.indices, settingsU, 9,
								update == HoppeQuadricUpdate::Carry ? &storeU : nullptr) };
							ASSERT_EQ(resultU.indices.size(), 9u);
							if (constraintWeight == 0.0f)
							{
								EXPECT_EQ(resultU.shapeError, 0.0f);
							}
							else
							{
								// 重みの倍率に依らない(4 と 16 で同じ値)。外周 = 0.3 s²(縁の拘束の平面の重み付き平均)、継ぎ目 = 両側の平均で s²/2。
								const float expectedU{ seam ? scale * std::sqrt(0.5f) : scale * std::sqrt(0.3f) };
								EXPECT_NEAR(resultU.shapeError, expectedU, scale * 1.0e-5f);
							}
							EXPECT_GE(resultU.error, resultU.shapeError);
						}
						EXPECT_FALSE(ReferencesPosition(mesh, result.indices, { 0.0f, 0.0f, 0.0f }));
						// 縮約端点の面積和 = 5s²/4。外周は (3s²/8)B × s²、継ぎ目は両側 (3s²/4)B × s²/2。
						// どちらも拘束 / 面積 = 3Bs²/10。面の距離、属性の重み、部品の削除はすべて 0。
						const float expected{ scale * std::sqrt(0.3f * constraintWeight) };
						EXPECT_NEAR(result.shapeError, expected, scale * 1.0e-6f);
						EXPECT_NEAR(result.error, expected, scale * 1.0e-6f);
						EXPECT_EQ(result.attributeError, 0.0f);
						EXPECT_EQ(result.partRemovalError, 0.0f);
						EXPECT_GE(result.error, result.shapeError);
						EXPECT_FALSE(result.relaxedTopology);
					}
				}
			}
		}
	}

	TEST(MeshletSimplifierBoundaryTest, QuadricPrefersStraightBoundaryOverRemovingCorner)
	{
		for (const bool attributes : { false, true })
		{
			for (const bool splitWedge : { false, true })
			{
				SCOPED_TRACE(::testing::Message() << "attributes=" << attributes << " splitWedge=" << splitWedge);
				RenderMeshData mesh{ MakeBoundaryErrorFan(1.0f) };
				// 別の矩形に、取り除いても外周が変わらない直線上の点 6 を置く。
				constexpr std::array<std::array<float, 2>, 6> points{
					std::array<float, 2>{ 3.0f, 0.0f }, { 4.0f, 0.0f }, { 5.0f, 0.0f },
					{ 5.0f, 1.0f }, { 3.0f, 1.0f }, { 4.0f, 0.5f }
				};
				for (const auto& p : points)
				{
					StaticMeshVertex v{ mesh.vertices[0] };
					v.position[0] = p[0];
					v.position[1] = p[1];
					mesh.vertices.push_back(v);
				}
				const std::vector<uint32_t> rectangle{ 5, 6, 10, 6, 7, 10, 7, 8, 10, 8, 9, 10, 9, 5, 10 };
				mesh.indices.insert(mesh.indices.end(), rectangle.begin(), rectangle.end());
				if (splitWedge)
				{
					StaticMeshVertex duplicate{ mesh.vertices[0] };
					duplicate.uv[0] = 1.0f;
					mesh.vertices.push_back(duplicate);
					mesh.indices[10] = 11;
				}
				std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
				std::vector<unsigned char> lock(mesh.vertices.size(), meshopt_SimplifyVertex_Lock);
				lock[0] = lock[6] = 0;
				if (splitWedge)
				{
					lock[11] = 0;
				}
				const float normalWeight{ attributes ? 1.0f : 0.0f };
				float error{ -1.0f };
				const std::vector<uint32_t> result{ SimplifyQuadricIndices(mesh, remap, lock, mesh.indices,
					{ normalWeight, normalWeight, normalWeight, 0.0f, 0.0f }, 24, &error) };
				ASSERT_EQ(result.size(), 24u);
				EXPECT_TRUE(ReferencesPosition(mesh, result, { 0.0f, 0.0f, 0.0f })) << "外周の角を先に削った";
				EXPECT_FALSE(ReferencesPosition(mesh, result, { 4.0f, 0.0f, 0.0f })) << "外周を保つ直線上の縮約を選んでいない";
				EXPECT_EQ(error, 0.0f);
			}
		}
	}

	TEST(MeshletSimplifierBoundaryTest, QuadricBoundaryCostDoesNotMultiplyWithWedgeCount)
	{
		for (const bool splitWedge : { false, true })
		{
			SCOPED_TRACE(splitWedge);
			RenderMeshData mesh{ MakeBoundaryErrorFan(1.0f) };
			RenderMeshData second{ MakeBoundaryErrorFan(1.0f) };
			second.vertices[4].position[0] = second.vertices[4].position[1] = 0.875f;
			for (StaticMeshVertex v : second.vertices)
			{
				v.position[0] += 3.0f;
				mesh.vertices.push_back(v);
			}
			for (const uint32_t i : second.indices)
			{
				mesh.indices.push_back(i + 5);
			}
			if (splitWedge)
			{
				StaticMeshVertex duplicate{ mesh.vertices[0] };
				duplicate.uv[0] = 1.0f;
				mesh.vertices.push_back(duplicate);
				mesh.indices[10] = 10;
			}
			std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
			std::vector<unsigned char> lock(mesh.vertices.size(), meshopt_SimplifyVertex_Lock);
			lock[0] = lock[5] = 0;
			if (splitWedge)
			{
				lock[10] = 0;
			}
			float error{ -1.0f };
			const std::vector<uint32_t> result{ SimplifyQuadricIndices(mesh, remap, lock, mesh.indices,
				{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }, 21, &error) };
			ASSERT_EQ(result.size(), 21u);
			// 角 0 の費用 3/8 < 角 5 の費用 7/16。ウェッジを分けても変わらない(各ウェッジへ重複して足すと 3/4 > 7/16 に逆転する)。
			EXPECT_FALSE(ReferencesPosition(mesh, result, { 0.0f, 0.0f, 0.0f }));
			EXPECT_TRUE(ReferencesPosition(mesh, result, { 3.0f, 0.0f, 0.0f }));
			// 旧 Quadric の返却誤差は位置二次形式のまま。面積 5/4 と境界重み 5/4 で正規化した 3/8 / (5/2)。
			EXPECT_NEAR(error, std::sqrt(0.15f), 1.0e-6f);
		}
	}

	// (1) 継ぎ目の頂点の内訳(§19.1)。Venice の主ビューで描画量の多い 20 資産(§17.2 の可視リストの順)。
	// 分母を分ける: 幾何頂点(位置で一意)と描画頂点(index が参照する頂点)。グループ境界の固定は DAG の数字なのでここには入らない(全体 1 回)。
	// - 理由: 同じ位置の頂点の間で違う属性(UV0 / 法線 / 接線の向き / 接線の符号 / 色 / UV1)。描画頂点の超過は「その属性を無視したら減る数」。
	// - 頂点の分類(meshoptimizer の分類を真似た近似。ライブラリの内部の分類そのものではない): Locked = サブメッシュ境界の Lock、
	//   Manifold = 1 ウェッジで開いた縁なし、Border = 1 ウェッジで開いた縁 2 本、Seam = 2 ウェッジで開いた縁なし、Complex = それ以外。
	//   ウェッジ = 位置が同じで index の違う頂点(接線だけの違いも別ウェッジ = meshoptimizer が見る単位)。
	// - simplifyWithUpdate(法線 0.5・UV0 0.25・Permissive・サブメッシュ境界 Lock)を全体 1 回で三角形 50% まで掛け、残った位置のうち
	//   位置が更新された率を分類ごとに数える。
	TEST(MeshletHoppeAudit, DISABLED_SeamBreakdown)
	{
		using namespace hoppe_audit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const char* const guids[]{ "36b9ae09850d84498f3efb732fed6667", "86562c1e5b7d734e9fb44cd93193c2f5", "2598ef508250514f91b7fb4e2a681fb9",
			"fe47bad80236754b9718e10bad43201c", "180b7f4c1b730d4a8262b04b0e082bbb", "723e47693717bb43b118acb8ac3ed542", "c8a4f632e164984e9a814fbf1947e558",
			"c87e0097b340e541ae0e1a889930ea21", "eeb40cec8c794342815b7bba7ec1602b", "da7b9e153e08d94986aaa89826f242a6", "c6acadcbd156554a9fa52feae3f8c083",
			"924637d4f33aa0438e7bd3e1cd3fcf16", "2315d77663226744a8269ad336f002ef", "35ca7b3019774b498af776f6287ac63b", "2c4f3247b872e64b8f8b94f45483ebb9",
			"8112dbccb5bc0a4ab43d0c96d5e8a8d5", "ad6580830798ac4988d9d3a867c7bb73", "18851f95d42ec14f908f6311f1e9deb4", "b334ea231ffd254d8093a74ef7e34e1d",
			"270254244c21cf4b8cec77e86cd09c55" };
		const std::map<std::string, std::filesystem::path> sources{ SourceAssets(cookedDir) };
		std::ofstream csv{ cookedDir.parent_path().parent_path() / "Saved" / "MeshletSeamBreakdown.csv" };
		csv << "guid,name,tris,renderVertices,positions,splitPositions,uv0,normal,normalOver1deg,tangentDir,tangentSign,color,uv1,tangentOnly,"
			   "extraUv0,extraNormal,extraTangent,extraColorUv1,"
			   "clsManifold,clsBorder,clsSeam,clsSeamTangentOnly,clsComplex,clsLocked,"
			   "updKeptManifold,updMovedManifold,updKeptBorder,updMovedBorder,updKeptSeam,updMovedSeam,updKeptComplex,updMovedComplex,updKeptLocked,updMovedLocked,updTris\n";
		for (const char* const guid : guids)
		{
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			RenderMeshData mesh{};
			ASSERT_TRUE(LoadCookInput(source->second, mesh)) << guid;
			const std::vector<uint32_t> remap{ PositionRemapOf(mesh) };
			const std::vector<unsigned char> lock{ SubmeshBorderLock(mesh, remap) };
			const bool hasExtended{ mesh.vertexAttributes.size() == mesh.vertices.size() };
			const bool hasColor{ (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 && hasExtended };
			const bool hasUv1{ (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 && hasExtended };
			std::map<uint32_t, std::vector<uint32_t>> verticesOf{};
			std::vector<unsigned char> used(mesh.vertices.size(), 0);
			for (const uint32_t v : mesh.indices)
			{
				used[v] = 1;
			}
			for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
			{
				if (used[v] != 0)
				{
					verticesOf[remap[v]].push_back(v);
				}
			}
			// 位置で同一視した辺の使用回数 → 位置ごとの開いた縁の数・3 枚以上の辺の有無。
			std::map<std::pair<uint32_t, uint32_t>, uint32_t> edgeUse{};
			for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ remap[mesh.indices[t + k]] }, b{ remap[mesh.indices[t + (k + 1) % 3]] };
					if (a != b)
					{
						++edgeUse[{ std::min(a, b), std::max(a, b) }];
					}
				}
			}
			std::unordered_map<uint32_t, uint32_t> openEdges{};
			std::unordered_map<uint32_t, uint32_t> complexEdges{};
			for (const auto& [edge, count] : edgeUse)
			{
				if (count == 1)
				{
					++openEdges[edge.first];
					++openEdges[edge.second];
				}
				else if (count > 2)
				{
					++complexEdges[edge.first];
					++complexEdges[edge.second];
				}
			}
			// 描画頂点の超過: 属性 X を無視して一意にした数との差。
			const auto uniqueIgnoring = [&](const bool ignoreUv0, const bool ignoreNormal, const bool ignoreTangent, const bool ignoreExtended)
			{
				std::set<std::string> keys{};
				for (const auto& [position, list] : verticesOf)
				{
					for (const uint32_t v : list)
					{
						const StaticMeshVertex& x{ mesh.vertices[v] };
						std::string key{ reinterpret_cast<const char*>(&position), sizeof(position) };
						if (!ignoreNormal)
						{
							key.append(reinterpret_cast<const char*>(x.normal), sizeof(x.normal));
						}
						if (!ignoreUv0)
						{
							key.append(reinterpret_cast<const char*>(x.uv), sizeof(x.uv));
						}
						if (!ignoreTangent)
						{
							key.append(reinterpret_cast<const char*>(x.tangent), sizeof(x.tangent));
						}
						if (!ignoreExtended && (hasColor || hasUv1))
						{
							key.append(reinterpret_cast<const char*>(&mesh.vertexAttributes[v]), sizeof(StaticMeshVertexAttributes));
						}
						keys.insert(key);
					}
				}
				return static_cast<uint64_t>(keys.size());
			};
			uint64_t renderVertices{ 0 };
			for (const auto& [position, list] : verticesOf)
			{
				renderVertices += list.size();
			}
			// 累積で外す(接線 → 色 / UV1 → UV0 → 法線)。各欄 = その属性を外して新たに減る描画頂点(残りは位置だけ = 幾何頂点)。
			const uint64_t withoutT{ uniqueIgnoring(false, false, true, false) };
			const uint64_t withoutTE{ uniqueIgnoring(false, false, true, true) };
			const uint64_t withoutTEU{ uniqueIgnoring(true, false, true, true) };
			const uint64_t withoutAll{ uniqueIgnoring(true, true, true, true) };
			const uint64_t extraTangent{ renderVertices - withoutT };
			const uint64_t extraExtended{ withoutT - withoutTE };
			const uint64_t extraUv0{ withoutTE - withoutTEU };
			const uint64_t extraNormal{ withoutTEU - withoutAll };

			enum Class : uint32_t
			{
				kManifold,
				kBorder,
				kSeam,
				kComplex,
				kLocked,
				kClassCount
			};
			std::unordered_map<uint32_t, uint32_t> classOf{};
			std::array<uint64_t, kClassCount> classCount{};
			uint64_t seamTangentOnly{ 0 };
			uint64_t split{ 0 }, uv0{ 0 }, normal{ 0 }, normalOver1{ 0 }, tangentDir{ 0 }, tangentSign{ 0 }, color{ 0 }, uv1{ 0 }, tangentOnly{ 0 };
			const double cos1{ std::cos(static_cast<double>(Math::DegreesToRadians(1.0f))) };
			for (const auto& [position, list] : verticesOf)
			{
				bool dUv0{ false }, dN{ false }, dN1{ false }, dT{ false }, dW{ false }, dC{ false }, dUv1{ false };
				const StaticMeshVertex& first{ mesh.vertices[list[0]] };
				for (const uint32_t v : list)
				{
					const StaticMeshVertex& x{ mesh.vertices[v] };
					dUv0 |= x.uv[0] != first.uv[0] || x.uv[1] != first.uv[1];
					dN |= x.normal[0] != first.normal[0] || x.normal[1] != first.normal[1] || x.normal[2] != first.normal[2];
					for (const uint32_t u : list)
					{
						const StaticMeshVertex& y{ mesh.vertices[u] };
						const double dot{ static_cast<double>(x.normal[0]) * y.normal[0] + static_cast<double>(x.normal[1]) * y.normal[1]
							+ static_cast<double>(x.normal[2]) * y.normal[2] };
						dN1 |= dot < cos1;
					}
					dT |= x.tangent[0] != first.tangent[0] || x.tangent[1] != first.tangent[1] || x.tangent[2] != first.tangent[2];
					dW |= x.tangent[3] != first.tangent[3];
					if (hasColor)
					{
						dC |= std::memcmp(mesh.vertexAttributes[v].color0, mesh.vertexAttributes[list[0]].color0, sizeof(mesh.vertexAttributes[v].color0)) != 0;
					}
					if (hasUv1)
					{
						dUv1 |= mesh.vertexAttributes[v].uv1[0] != mesh.vertexAttributes[list[0]].uv1[0] || mesh.vertexAttributes[v].uv1[1] != mesh.vertexAttributes[list[0]].uv1[1];
					}
				}
				const bool onlyTangent{ !dUv0 && !dN && !dC && !dUv1 && (dT || dW) };
				if (list.size() > 1)
				{
					++split;
					uv0 += dUv0 ? 1u : 0u;
					normal += dN ? 1u : 0u;
					normalOver1 += dN1 ? 1u : 0u;
					tangentDir += dT ? 1u : 0u;
					tangentSign += dW ? 1u : 0u;
					color += dC ? 1u : 0u;
					uv1 += dUv1 ? 1u : 0u;
					tangentOnly += onlyTangent ? 1u : 0u;
				}
				const auto open{ openEdges.find(position) };
				const uint32_t openCount{ open != openEdges.end() ? open->second : 0u };
				const bool complexEdge{ complexEdges.count(position) != 0 };
				Class cls{ kComplex };
				if (lock[list[0]] != 0)
				{
					cls = kLocked;
				}
				else if (!complexEdge && list.size() == 1 && openCount == 0)
				{
					cls = kManifold;
				}
				else if (!complexEdge && list.size() == 1 && openCount == 2)
				{
					cls = kBorder;
				}
				else if (!complexEdge && list.size() == 2 && openCount == 0)
				{
					cls = kSeam;
					seamTangentOnly += onlyTangent ? 1u : 0u;
				}
				classOf[position] = cls;
				++classCount[cls];
			}
			// simplifyWithUpdate を 50% まで掛けて、残った位置のうち位置が更新された率。
			std::array<uint64_t, kClassCount> kept{}, moved{};
			uint64_t updatedTriangles{ 0 };
			{
				std::vector<float> positions(mesh.vertices.size() * 3), attributes(mesh.vertices.size() * 5);
				for (size_t v = 0; v < mesh.vertices.size(); ++v)
				{
					std::memcpy(&positions[v * 3], mesh.vertices[v].position, sizeof(float) * 3);
					std::memcpy(&attributes[v * 5], mesh.vertices[v].normal, sizeof(float) * 5);
				}
				const float weights[5]{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f };
				std::vector<uint32_t> result{ mesh.indices };
				float error{ 0.0f };
				result.resize(meshopt_simplifyWithUpdate(result.data(), result.size(), positions.data(), mesh.vertices.size(), sizeof(float) * 3,
					attributes.data(), sizeof(float) * 5, weights, 5, lock.data(), mesh.indices.size() / 2 / 3 * 3, FLT_MAX,
					meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive, &error));
				updatedTriangles = result.size() / 3;
				double diag2{ 0.0 };
				{
					std::array<double, 3> lo{ DBL_MAX, DBL_MAX, DBL_MAX }, hi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
					for (const StaticMeshVertex& x : mesh.vertices)
					{
						for (uint32_t i = 0; i < 3; ++i)
						{
							lo[i] = std::min(lo[i], static_cast<double>(x.position[i]));
							hi[i] = std::max(hi[i], static_cast<double>(x.position[i]));
						}
					}
					for (uint32_t i = 0; i < 3; ++i)
					{
						diag2 += (hi[i] - lo[i]) * (hi[i] - lo[i]);
					}
				}
				const double moveThreshold2{ diag2 * 1.0e-10 };
				std::unordered_map<uint32_t, bool> movedOf{};
				for (const uint32_t v : result)
				{
					// 単位立方体への変換の往復の丸めを除くため、対角 × 1e-5 を超えた移動だけ数える(§15.3 と同じしきい値)。
					double moved2{ 0.0 };
					for (uint32_t i = 0; i < 3; ++i)
					{
						const double d{ static_cast<double>(positions[static_cast<size_t>(v) * 3 + i]) - mesh.vertices[v].position[i] };
						moved2 += d * d;
					}
					const bool changed{ moved2 > moveThreshold2 };
					bool& m{ movedOf[remap[v]] };
					m = m || changed;
				}
				for (const auto& [position, isMoved] : movedOf)
				{
					const auto cls{ classOf.find(position) };
					if (cls == classOf.end())
					{
						continue;
					}
					++kept[cls->second];
					moved[cls->second] += isMoved ? 1u : 0u;
				}
			}
			const std::string name{ source->second.stem().string() };
			const double positions{ static_cast<double>(verticesOf.size()) };
			const auto pctPos = [&](const uint64_t n) { return 100.0 * static_cast<double>(n) / std::max(positions, 1.0); };
			const auto pctVtx = [&](const uint64_t n) { return 100.0 * static_cast<double>(n) / std::max(static_cast<double>(renderVertices), 1.0); };
			const auto pctOf = [](const uint64_t n, const uint64_t d) { return d > 0 ? 100.0 * static_cast<double>(n) / static_cast<double>(d) : 0.0; };
			std::printf("[seam] %-36s tris %7zu render %7llu geo %7zu (render/geo %.2f) | split geo %5.1f%% | of geo: uv0 %5.1f N %5.1f N>1deg %5.1f "
						"Tdir %5.1f Tsign %5.1f C %5.1f UV1 %5.1f T-only %5.1f | render extra by (cumulative T, C/UV1, UV0, N): %5.1f%% %5.1f%% %5.1f%% %5.1f%%\n",
				name.c_str(), mesh.indices.size() / 3, renderVertices, verticesOf.size(), static_cast<double>(renderVertices) / std::max(positions, 1.0),
				pctPos(split), pctPos(uv0), pctPos(normal), pctPos(normalOver1), pctPos(tangentDir), pctPos(tangentSign), pctPos(color), pctPos(uv1),
				pctPos(tangentOnly), pctVtx(extraTangent), pctVtx(extraExtended), pctVtx(extraUv0), pctVtx(extraNormal));
			std::printf("[class] %-36s geo: manifold %5.1f%% border %5.1f%% seam %5.1f%% (T-only %5.1f%%) complex %5.1f%% locked %5.1f%% | "
						"update50%% moved: manifold %5.1f%% border %5.1f%% seam %5.1f%% complex %5.1f%% locked %5.1f%% (tris %llu)\n",
				name.c_str(), pctPos(classCount[kManifold]), pctPos(classCount[kBorder]), pctPos(classCount[kSeam]), pctPos(seamTangentOnly),
				pctPos(classCount[kComplex]), pctPos(classCount[kLocked]), pctOf(moved[kManifold], kept[kManifold]), pctOf(moved[kBorder], kept[kBorder]),
				pctOf(moved[kSeam], kept[kSeam]), pctOf(moved[kComplex], kept[kComplex]), pctOf(moved[kLocked], kept[kLocked]), updatedTriangles);
			csv << guid << "," << name << "," << mesh.indices.size() / 3 << "," << renderVertices << "," << verticesOf.size() << "," << split << "," << uv0 << ","
				<< normal << "," << normalOver1 << "," << tangentDir << "," << tangentSign << "," << color << "," << uv1 << "," << tangentOnly << ","
				<< extraUv0 << "," << extraNormal << "," << extraTangent << "," << extraExtended;
			for (uint32_t c = 0; c < kClassCount; ++c)
			{
				csv << "," << classCount[c];
				if (c == kSeam)
				{
					csv << "," << seamTangentOnly;
				}
			}
			for (uint32_t c = 0; c < kClassCount; ++c)
			{
				csv << "," << kept[c] << "," << moved[c];
			}
			csv << "," << updatedTriangles << "\n";
			std::fflush(stdout);
		}
	}

	// (2) 全体 1 回の簡約の比較(§19 関門 A)。
	TEST(MeshletHoppeAudit, DISABLED_SingleSimplifyCompare)
	{
		using namespace hoppe_audit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletHoppeRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletHoppeRequest.txt が無い";
		}
		const std::map<std::string, std::filesystem::path> sources{ SourceAssets(cookedDir) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string guid{}, name{}, variantList{};
			uint64_t targetTriangles{ 0 };
			if (!(fields >> guid >> targetTriangles >> name >> variantList))
			{
				continue;
			}
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			std::istringstream variants{ variantList };
			std::string variant{};
			while (std::getline(variants, variant, ','))
			{
				RenderMeshData mesh{};
				ASSERT_TRUE(LoadCookInput(source->second, mesh));
				const size_t sourceVertices{ mesh.vertices.size() };
				std::vector<uint32_t> remap{ PositionRemapOf(mesh) };
				const std::vector<unsigned char> lock{ SubmeshBorderLock(mesh, remap) };
				const size_t targetIndexCount{ static_cast<size_t>(targetTriangles) * 3 };
				std::vector<uint32_t> result{};
				float error{ 0.0f }, shapeError{ 0.0f }, attributeError{ 0.0f };
				uint32_t appended{ 0 }, splits{ 0 }, movedBoundary{ 0 }, prunedComponents{ 0 }, chainSteps{ 0 };
				const PlatformInstant start{ PlatformInstant::Now() };
				if (variant == "L0")
				{
					result = mesh.indices; // 簡約なし(取り込んだ LOD0 そのもの = 比較の床)
				}
				else if (variant == "MA" || variant == "MU")
				{
					// meshoptimizer の現設定(法線 0.5・UV0 0.25・ErrorAbsolute | Permissive・サブメッシュ境界を Lock)。MU = 頂点を動かす版。
					const float weights[5]{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f };
					const uint32_t options{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) };
					if (variant == "MA")
					{
						result.assign(mesh.indices.size(), 0);
						result.resize(meshopt_simplifyWithAttributes(result.data(), mesh.indices.data(), mesh.indices.size(), mesh.vertices[0].position,
							mesh.vertices.size(), sizeof(StaticMeshVertex), mesh.vertices[0].normal, sizeof(StaticMeshVertex), weights, 5, lock.data(),
							targetIndexCount, FLT_MAX, options, &error));
					}
					else
					{
						std::vector<float> positions(mesh.vertices.size() * 3), attributes(mesh.vertices.size() * 5);
						for (size_t v = 0; v < mesh.vertices.size(); ++v)
						{
							std::memcpy(&positions[v * 3], mesh.vertices[v].position, sizeof(float) * 3);
							std::memcpy(&attributes[v * 5], mesh.vertices[v].normal, sizeof(float) * 5);
						}
						result = mesh.indices;
						result.resize(meshopt_simplifyWithUpdate(result.data(), result.size(), positions.data(), mesh.vertices.size(), sizeof(float) * 3,
							attributes.data(), sizeof(float) * 5, weights, 5, lock.data(), targetIndexCount, FLT_MAX, options, &error));
						for (size_t v = 0; v < mesh.vertices.size(); ++v)
						{
							std::memcpy(mesh.vertices[v].position, &positions[v * 3], sizeof(float) * 3);
							const float* const n{ &attributes[v * 5] };
							const float l{ std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
							for (uint32_t i = 0; i < 3; ++i)
							{
								mesh.vertices[v].normal[i] = l > 0.0f ? n[i] / l : n[i];
							}
						}
					}
				}
				else if (variant == "Q")
				{
					result = SimplifyQuadricIndices(mesh, remap, lock, mesh.indices, std::vector<float>{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f }, targetIndexCount, &error);
				}
				else if (variant.size() > 1 && variant[0] == 'C' && variant[1] == 'H')
				{
					// §20 の段の積み重ね: "C" + 変種 = メッシュ全体を DAG と同じ 1 段 50% ずつ重ねて目標まで簡約する(グループ境界なし)。
					// §21: w1 = 重みを LOD0 全体から 1 回決めて全段で使う、q1 = 元の面の二次形式を段をまたいで持ち越す(BuildMeshlets と同じ)。
					HoppeSimplifySettings settings{ ParseHoppeVariant(variant.substr(1)) };
					const bool carry{ settings.quadricUpdate == HoppeQuadricUpdate::Carry };
					if (settings.weightsFromSource || carry)
					{
						settings.reference = ComputeHoppeWeightReference(mesh, remap, mesh.indices);
					}
					HoppeQuadricStore store{};
					if (carry)
					{
						store.Initialize(mesh, remap, lock, mesh.indices, settings);
					}
					result = mesh.indices;
					while (result.size() > targetIndexCount)
					{
						const size_t stepTarget{ std::max(targetIndexCount, result.size() / 2 / 3 * 3) };
						HoppeSimplifyResult hoppe{ SimplifyHoppe(mesh, remap, lock, result, settings, stepTarget, carry ? &store : nullptr) };
						if (hoppe.indices.size() >= result.size())
						{
							break;
						}
						if (carry)
						{
							store.Commit(hoppe);
							store.EndLevel();
						}
						++chainSteps;
						result = std::move(hoppe.indices);
						error = std::max(error, hoppe.error);
						shapeError = std::max(shapeError, hoppe.shapeError);
						attributeError = std::max(attributeError, hoppe.attributeError);
						appended += hoppe.appendedVertices;
					}
					if (result.size() > targetIndexCount)
					{
						prunedComponents = PruneSmallestComponents(mesh, remap, targetIndexCount, result);
					}
				}
				else if (!variant.empty() && variant[0] == 'H')
				{
					const HoppeSimplifySettings settings{ ParseHoppeVariant(variant) };
					HoppeSimplifyResult hoppe{ SimplifyHoppe(mesh, remap, lock, mesh.indices, settings, targetIndexCount) };
					result = std::move(hoppe.indices);
					error = hoppe.error;
					shapeError = hoppe.shapeError;
					attributeError = hoppe.attributeError;
					appended = hoppe.appendedVertices;
					splits = hoppe.hardEdgeSplits;
					movedBoundary = hoppe.movedBoundaryPositions;
					if (result.size() > targetIndexCount)
					{
						// 部品を消さない簡約は小部品の多い資産(植木鉢)で目標に届かない。DAG と同じく小さい部品から消して目標に合わせる。
						prunedComponents = PruneSmallestComponents(mesh, remap, targetIndexCount, result);
					}
				}
				else
				{
					ADD_FAILURE() << "不明な変種 " << variant;
					continue;
				}
				const double seconds{ static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9 };
				std::printf("[a19one] %s %s target %llu -> %zu tris | verts %zu (source %zu, appended %u, hard-edge %u, moved boundary pos %u, pruned parts %u) | "
							"error %.5g shape %.5g attr %.5g | chain steps %u | %.2f s\n",
					name.c_str(), variant.c_str(), targetTriangles, result.size() / 3, UniqueCount(result), sourceVertices, appended, splits, movedBoundary, prunedComponents,
					error, shapeError, attributeError, chainSteps, seconds);
				std::fflush(stdout);
				WriteObj(savedDir / ("a19one_" + name + "_" + variant + ".obj"), mesh, result);
			}
		}
	}

	// (3) DAG の切り口の比較(§19 の DAG での関門): Samples/Sandbox/Saved/MeshletHoppeDagRequest.txt の各行
	// 「<guid> <距離 m> <三角形数> <名前> <変種,...>」について、変種ごとに cook と同じ入力(MikkTSpace の接線を作り直した取り込み済みジオメトリ)から
	// BuildMeshlets し、同じ距離で T を二分探索して三角形数を合わせた切り口を Samples/Sandbox/Saved/a19dag_<名前>_<変種>.obj に書く。
	// 変種: "V3" = 既定(meshoptimizer)、"U25" = 頂点を動かす meshoptimizer(段 1 から・法線 0.25。§16)、"H..." = simplifier = Hoppe
	// (設定は ParseHoppeVariant と同じ書き方)。カメラ・視野は §17.3 と同じ(1080p・縦 58.7155°・境界の中心から −X 方向)。
	TEST(MeshletHoppeAudit, DISABLED_DagMatchCut)
	{
		using namespace hoppe_audit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletHoppeDagRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletHoppeDagRequest.txt が無い";
		}
		const std::map<std::string, std::filesystem::path> sources{ SourceAssets(cookedDir) };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string guid{}, name{}, variantList{};
			double distance{ 0.0 };
			uint64_t targetTriangles{ 0 };
			if (!(fields >> guid >> distance >> targetTriangles >> name >> variantList))
			{
				continue;
			}
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			std::istringstream variants{ variantList };
			std::string variant{};
			while (std::getline(variants, variant, ','))
			{
				RenderMeshData mesh{};
				ASSERT_TRUE(LoadCookInput(source->second, mesh));
				const size_t sourceVertices{ mesh.vertices.size() };
				MeshletBuildDiagnostics diagnostics{};
				MeshletBuildOptions options{};
				options.diagnostics = &diagnostics;
				// §20 の切り分けの修飾(変種の後ろに "+" 区切り): G<n> = グループの目標クラスタ数、Lhs / Lss / Lsc = 段の誤差を
				// Hoppe の形の誤差 / 位置の標本距離 / 標本距離で頭打ち、Mx = グループ誤差を max(子, 段) で積む。出力名は変種の全体。
				const std::string fullVariant{ variant };
				bool sweepCuts{ false };
				{
					std::istringstream modifiers{ fullVariant };
					std::string modifier{};
					std::getline(modifiers, variant, '+');
					while (std::getline(modifiers, modifier, '+'))
					{
						// cook と共有する印(R / F0 / X / L / S。§51.12 ApplyMeshletBuildVariantToken)を先に当てる。H / V3 は先頭の変種で決めるのでここには来ない。
						if (modifier != "H" && modifier != "V3" && ApplyMeshletBuildVariantToken(options, modifier))
						{
							continue;
						}
						if (modifier.size() > 1 && modifier[0] == 'G')
						{
							options.groupTargetClusters = static_cast<uint32_t>(std::stoul(modifier.substr(1)));
						}
						else if (modifier == "Lhs")
						{
							options.lodErrorSource = MeshletLodErrorSource::HoppeShape;
						}
						else if (modifier == "Lss")
						{
							options.lodErrorSource = MeshletLodErrorSource::SampledShape;
						}
						else if (modifier == "Lsc")
						{
							options.lodErrorSource = MeshletLodErrorSource::ShapeCapped;
						}
						else if (modifier == "Mx")
						{
							options.groupErrorMax = true;
						}
						else if (modifier == "Ts")
						{
							// §39: 一致の切り口に加えて、T 0.8 の切り口(<名前>@T08)と目標 × 割合の切り口(<名前>@<割合>)も書く。
							sweepCuts = true;
						}
						else if (modifier.size() > 2 && modifier[0] == 'C' && modifier[1] == 's')
						{
							// §23: Cs<n> = 連結成分の三角形数の平均が n 以下のグループだけ二次形式を持ち越す(hoppeCarrySmallPartsMeanTriangles)。
							options.hoppeCarrySmallPartsMeanTriangles = std::stof(modifier.substr(2));
						}
						else if (modifier == "Lz")
						{
							// §24: Lz = 段の誤差を LOD0 に対して測り直す(Lod0Sampled)。Zq<分位>(1 = 最大)・Zn<法線の項の係数>。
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
							ADD_FAILURE() << "不明な修飾 " << modifier;
						}
					}
				}
				if (variant == "U25")
				{
					options.vertexUpdateFromLevel = 1;
					options.vertexUpdateNormalWeight = 0.25f;
				}
				else if (!variant.empty() && variant[0] == 'H')
				{
					options.simplifier = MeshletSimplifier::Hoppe;
					options.hoppe = ParseHoppeVariant(variant);
				}
				else if (variant != "V3")
				{
					ADD_FAILURE() << "不明な変種 " << variant;
					continue;
				}
				// §38: 縁の実際のずれを測るための元の位置と三角形(BuildMeshlets は頂点を足す)。
				std::vector<std::array<float, 3>> sourcePositions(mesh.vertices.size());
				for (size_t v = 0; v < mesh.vertices.size(); ++v)
				{
					sourcePositions[v] = { mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2] };
				}
				const std::vector<uint32_t> sourceIndices{ mesh.indices };
				const PlatformInstant start{ PlatformInstant::Now() };
				BuildMeshlets(mesh, options);
				const double seconds{ static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9 };
				const double camera[3]{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) - distance,
					0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()), 0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
				const auto project = [&](const float* c, const float radius, const float error)
				{
					const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
					return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
				};
				const auto triangleCountOf = [](const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFFu; };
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
							triangles += triangleCountOf(mesh.meshlets[m]);
						}
					}
					return triangles;
				};
				std::vector<uint32_t> chosen{};
				const uint64_t trianglesAt08{ cutAt(0.8, chosen) };
				const size_t clustersAt08{ chosen.size() };
				double lo{ 0.8 }, hi{ 0.8 };
				for (uint32_t i = 0; i < 60 && cutAt(hi, chosen) > targetTriangles; ++i)
				{
					lo = hi;
					hi *= 2.0;
				}
				// §20: T = 0.8 で既に目標より少ない(Chair は §19 で 254 / 504 枚の切り口を比べていた)ときは T を下げて探す。
				if (lo == hi)
				{
					lo = 0.5 * hi;
					for (uint32_t i = 0; i < 60 && cutAt(lo, chosen) <= targetTriangles; ++i)
					{
						hi = lo;
						lo *= 0.5;
					}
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
					const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
					const uint32_t triCount{ triangleCountOf(meshlet) };
					for (uint32_t t = 0; t < triCount; ++t)
					{
						const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
						for (uint32_t k = 0; k < 3; ++k)
						{
							cut.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
						}
					}
				}
				// §38: 開いた縁の実際のずれ。元の開いた縁(位置で溶接して 1 枚の三角形だけが使う辺)の線分から、切り口の開いた縁の頂点までの距離と、
				// その頂点を含むクラスタの返した誤差(lodError)との比。
				{
					using Key = std::array<float, 3>;
					const auto weldIds = [](const auto& positionOf, const std::vector<uint32_t>& indices, std::vector<Key>& points)
					{
						std::map<Key, uint32_t> weld{};
						std::vector<uint32_t> ids(indices.size());
						for (size_t i = 0; i < indices.size(); ++i)
						{
							const Key key{ positionOf(indices[i]) };
							const auto inserted{ weld.emplace(key, static_cast<uint32_t>(points.size())) };
							if (inserted.second)
							{
								points.push_back(key);
							}
							ids[i] = inserted.first->second;
						}
						return ids;
					};
					const auto openEdges = [](const std::vector<uint32_t>& ids)
					{
						std::map<std::pair<uint32_t, uint32_t>, uint32_t> edgeUse{};
						for (size_t t = 0; t + 2 < ids.size(); t += 3)
						{
							for (uint32_t k = 0; k < 3; ++k)
							{
								const uint32_t a{ ids[t + k] }, b{ ids[t + (k + 1) % 3] };
								if (a != b)
								{
									++edgeUse[{ std::min(a, b), std::max(a, b) }];
								}
							}
						}
						std::vector<std::pair<uint32_t, uint32_t>> open{};
						for (const auto& [edge, count] : edgeUse)
						{
							if (count == 1)
							{
								open.push_back(edge);
							}
						}
						return open;
					};
					std::vector<Key> sourcePoints{}, cutPoints{};
					const std::vector<uint32_t> sourceIds{ weldIds([&](const uint32_t v) { return sourcePositions[v]; }, sourceIndices, sourcePoints) };
					const std::vector<uint32_t> cutIds{ weldIds([&](const uint32_t v)
						{ return Key{ mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2] }; }, cut, cutPoints) };
					const std::vector<std::pair<uint32_t, uint32_t>> sourceOpen{ openEdges(sourceIds) };
					std::vector<double> distance2(cutPoints.size(), -1.0);
					for (const auto& [a, b] : openEdges(cutIds))
					{
						for (const uint32_t v : { a, b })
						{
							if (distance2[v] >= 0.0)
							{
								continue;
							}
							const Key& p{ cutPoints[v] };
							double best{ DBL_MAX };
							for (const auto& [s0, s1] : sourceOpen)
							{
								const Key& e0{ sourcePoints[s0] };
								const Key& e1{ sourcePoints[s1] };
								double d[3]{}, w[3]{};
								double dd{ 0.0 }, dw{ 0.0 };
								for (uint32_t i = 0; i < 3; ++i)
								{
									d[i] = static_cast<double>(e1[i]) - e0[i];
									w[i] = static_cast<double>(p[i]) - e0[i];
									dd += d[i] * d[i];
									dw += d[i] * w[i];
								}
								const double t{ dd > 0.0 ? std::clamp(dw / dd, 0.0, 1.0) : 0.0 };
								double r2{ 0.0 };
								for (uint32_t i = 0; i < 3; ++i)
								{
									const double r{ w[i] - t * d[i] };
									r2 += r * r;
								}
								best = std::min(best, r2);
							}
							distance2[v] = best;
						}
					}
					std::vector<double> distances{};
					for (const double d2 : distance2)
					{
						if (d2 >= 0.0)
						{
							distances.push_back(std::sqrt(d2));
						}
					}
					std::sort(distances.begin(), distances.end());
					const auto quantile = [](const std::vector<double>& sorted, const double q)
					{
						return sorted.empty() ? 0.0 : sorted[std::min(sorted.size() - 1, static_cast<size_t>(q * static_cast<double>(sorted.size())))];
					};
					const double ex{ static_cast<double>(mesh.boundsMax.GetX()) - mesh.boundsMin.GetX() };
					const double ey{ static_cast<double>(mesh.boundsMax.GetY()) - mesh.boundsMin.GetY() };
					const double ez{ static_cast<double>(mesh.boundsMax.GetZ()) - mesh.boundsMin.GetZ() };
					const double extent2{ ex * ex + ey * ey + ez * ez };
					const double epsilon{ 1.0e-5 * std::sqrt(extent2) };
					// クラスタごと: 縁の頂点の最大のずれと lodError。
					std::vector<double> ratios{};
					uint64_t boundaryClusters{ 0 }, zeroClusters{ 0 };
					double maxBoundaryLodError{ 0.0 };
					size_t cursor{ 0 };
					for (const uint32_t m : chosen)
					{
						const uint32_t count{ 3u * triangleCountOf(mesh.meshlets[m]) };
						double worst{ -1.0 };
						for (uint32_t k = 0; k < count; ++k)
						{
							worst = std::max(worst, distance2[cutIds[cursor + k]]);
						}
						cursor += count;
						if (worst < 0.0)
						{
							continue;
						}
						++boundaryClusters;
						const double lodError{ mesh.meshletCullInfo[m].lodError };
						maxBoundaryLodError = std::max(maxBoundaryLodError, lodError);
						const double worstDistance{ std::sqrt(worst) };
						if (worstDistance <= epsilon)
						{
							++zeroClusters;
							continue;
						}
						ratios.push_back(lodError / worstDistance);
					}
					std::sort(ratios.begin(), ratios.end());
					std::printf("[a38edge] %s %s | source open edges %zu | cut boundary verts %zu: dist P50 %.5g P99 %.5g max %.5g | boundary clusters %llu (zero-dist %llu) "
								"lodError max %.5g | lodError/maxDist P10 %.3g P50 %.3g P90 %.3g\n",
						name.c_str(), fullVariant.c_str(), sourceOpen.size(), distances.size(), quantile(distances, 0.5), quantile(distances, 0.99),
						distances.empty() ? 0.0 : distances.back(), boundaryClusters, zeroClusters, maxBoundaryLodError, quantile(ratios, 0.1), quantile(ratios, 0.5),
						quantile(ratios, 0.9));
				}
				uint64_t roots{ 0 }, rootTriangles{ 0 };
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					if (mesh.meshletCullInfo[m].parentError > 1.0e30f)
					{
						++roots;
						rootTriangles += triangleCountOf(mesh.meshlets[m]);
					}
				}
				// §20: 切り口のクラスタを作った段(LOD0 = 0。持ち越したクラスタは作った段のまま)ごとの三角形数と、全段のグループ境界の固定の割合。
				{
					std::vector<uint64_t> trianglesByLevel{};
					for (const uint32_t m : chosen)
					{
						const uint32_t group{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
						const uint32_t level{ group == kNoMeshletDagGroup ? 0u : mesh.dagGroups[group].level + 1u };
						if (trianglesByLevel.size() <= level)
						{
							trianglesByLevel.resize(static_cast<size_t>(level) + 1u, 0);
						}
						trianglesByLevel[level] += triangleCountOf(mesh.meshlets[m]);
					}
					uint64_t positions{ 0 }, groupBorder{ 0 }, submeshBorder{ 0 };
					for (size_t level = 1; level < diagnostics.levels.size(); ++level)
					{
						positions += diagnostics.levels[level].uniquePositions;
						groupBorder += diagnostics.levels[level].lockedGroupBorder;
						submeshBorder += diagnostics.levels[level].lockedSubmeshBorder;
					}
					std::printf("[a20cut] %s %s | locked group border %.2f%% submesh %.2f%% of %llu positions | cut tris by level:", name.c_str(), fullVariant.c_str(),
						positions > 0 ? 100.0 * static_cast<double>(groupBorder) / static_cast<double>(positions) : 0.0,
						positions > 0 ? 100.0 * static_cast<double>(submeshBorder) / static_cast<double>(positions) : 0.0, positions);
					for (size_t level = 0; level < trianglesByLevel.size(); ++level)
					{
						std::printf(" L%zu=%llu", level, trianglesByLevel[level]);
					}
					std::printf("\n");
				}
				std::printf("[a19dag] %s %s D %.1f | T0.8 %llu tris / %zu cl | target %llu: T %.4g -> %llu tris / %zu cl | verts total %zu (source %zu, +%.1f%%) "
							"cut-unique %zu | clusters %zu, roots %llu cl / %llu tris | %.2f s\n",
					name.c_str(), fullVariant.c_str(), distance, trianglesAt08, clustersAt08, targetTriangles, hi, matched, chosen.size(), mesh.vertices.size(),
					sourceVertices, 100.0 * (static_cast<double>(mesh.vertices.size()) / static_cast<double>(sourceVertices) - 1.0), UniqueCount(cut),
					mesh.meshlets.size(), roots, rootTriangles, seconds);
				if (diagnostics.hoppeAreaSpread > 0.0)
				{
					std::printf("  [a41] area spread (median / mean) %.4g\n", diagnostics.hoppeAreaSpread);
				}
				{
					// §51: 実データ = ストリーミングの cook 形式(根ブロック + ページ。頂点はページ内で一意 = 段をまたぐ共有は同じページの中だけ効く)。
					MeshStreamingLayout layout{};
					std::string layoutError{};
					std::printf("  [a51data] referenced unique vertices %zu of %zu (vertexAttributes %zu = 0 でなければページ化しない)\n", UniqueCount(mesh.meshletVertices), mesh.vertices.size(),
						mesh.vertexAttributes.size());
					if (BuildMeshStreamingLayout(mesh, MeshStreamingBuildOptions{}, layout, &layoutError))
					{
						uint64_t pageVertices{ 0 };
						for (const MeshStreamingPage& page : layout.pages)
						{
							pageVertices += page.vertexCount;
						}
						std::printf("  [a51data] paged %d root %zu B (%u vertices) pages %zu (%zu B, %llu vertices) total %zu B\n", layout.paged ? 1 : 0, layout.rootBlock.size(),
							layout.root.vertexCount, layout.pages.size(), layout.pageData.size(), pageVertices, layout.rootBlock.size() + layout.pageData.size());
					}
					else
					{
						std::printf("  [a51data] layout failed: %s\n", layoutError.c_str());
					}
				}
				{
					// §51.12: 法線ストリーム分離のオフライン見積もり(描画・形式は変えない。byte を数えるだけ)。
					// 足した頂点(index >= LOD0 の頂点数)を LOD0 の頂点と「法線以外の属性(位置・UV・接線の w・追加属性)」で照合し、
					// 法線だけが違う複製(normal-only)と、位置などが違う新規(new。頂点を動かす簡約の分)に分ける。
					const auto align4 = [](const size_t n) { return (n + 3u) & ~static_cast<size_t>(3u); };
					std::map<std::array<float, 6>, uint32_t> byAttributes{};
					const auto keyOf = [&](const uint32_t v)
					{
						const StaticMeshVertex& x{ mesh.vertices[v] };
						return std::array<float, 6>{ x.position[0], x.position[1], x.position[2], x.uv[0], x.uv[1], x.tangent[3] };
					};
					for (uint32_t v = 0; v < sourceVertices && v < mesh.vertices.size(); ++v)
					{
						byAttributes.emplace(keyOf(v), v);
					}
					std::vector<uint32_t> normalOnlyOf(mesh.vertices.size(), UINT32_MAX);
					size_t normalOnly{ 0 }, fresh{ 0 };
					for (uint32_t v = static_cast<uint32_t>(sourceVertices); v < mesh.vertices.size(); ++v)
					{
						const auto it{ byAttributes.find(keyOf(v)) };
						const bool sameAttributes{ it != byAttributes.end()
							&& (mesh.vertexAttributes.empty() || std::memcmp(&mesh.vertexAttributes[it->second], &mesh.vertexAttributes[v], sizeof(StaticMeshVertexAttributes)) == 0) };
						if (sameAttributes)
						{
							normalOnlyOf[v] = it->second;
							++normalOnly;
						}
						else
						{
							++fresh;
						}
					}
					// 現行の形式の byte(ページ化しない形): 頂点 16 B + クラスタごとの頂点参照 4 B + 三角形 4 B + クラスタのヘッダ(meshlet + cull info)。
					const size_t clusterHeaders{ mesh.meshlets.size() * (sizeof(StaticMeshMeshlet) + sizeof(MeshletCullInfo)) };
					const size_t refsAndTriangles{ mesh.meshletVertices.size() * 4u + mesh.meshletTriangles.size() * 4u };
					const size_t bytesCurrent{ mesh.vertices.size() * kPackedMeshVertexStride + refsAndTriangles + clusterHeaders };
					// 疎な上書き: 基底の頂点 = LOD0 + new。参照は複製元(LOD0)へ向ける(byte 不変)。クラスタごとに normal-only を参照するローカル頂点に
					// (ローカル番号 1 B + 法線 oct16 4 B + 接線の角 2 B)= 7 B、上書きのあるクラスタに見出し 4 B、4 B 境界に切り上げ。
					// 密な形: 上書きのあるクラスタの全ローカル頂点 × 6 B + 見出し 4 B。
					size_t sparseBytes{ 0 }, denseBytes{ 0 }, clustersWithOverride{ 0 }, overrideEntries{ 0 };
					std::vector<std::byte> overrideStream{};
					for (const StaticMeshMeshlet& meshlet : mesh.meshlets)
					{
						const uint32_t vertexCount{ meshlet.counts & 0xFFu };
						uint32_t count{ 0 };
						for (uint32_t i = 0; i < vertexCount; ++i)
						{
							const uint32_t g{ mesh.meshletVertices[meshlet.vertexOffset + i] };
							if (g < normalOnlyOf.size() && normalOnlyOf[g] != UINT32_MAX)
							{
								++count;
								// 符号化の見積もり用の 8 B のレコード(ローカル番号 1 B・詰め物 1 B・法線 4 B・接線 2 B)。
								int16_t packedNormal[2]{};
								EncodeOctNormalSnorm16(mesh.vertices[g].normal, packedNormal);
								const uint16_t frame{ EncodeTangentFrame(packedNormal, mesh.vertices[g].tangent) };
								std::byte record[8]{};
								record[0] = static_cast<std::byte>(i);
								std::memcpy(record + 2, packedNormal, 4);
								std::memcpy(record + 6, &frame, 2);
								overrideStream.insert(overrideStream.end(), record, record + 8);
							}
						}
						if (count > 0)
						{
							++clustersWithOverride;
							overrideEntries += count;
							sparseBytes += 4u + align4(static_cast<size_t>(count) * 7u);
							denseBytes += 4u + align4(static_cast<size_t>(vertexCount) * 6u);
						}
					}
					const size_t baseVertices{ sourceVertices + fresh };
					const size_t bytesSparse{ baseVertices * kPackedMeshVertexStride + refsAndTriangles + clusterHeaders + sparseBytes };
					const size_t bytesDense{ baseVertices * kPackedMeshVertexStride + refsAndTriangles + clusterHeaders + denseBytes };
					// 圧縮後(meshoptimizer の頂点コーデック): 16 B の頂点列(現行 = 全頂点 / 疎 = 基底の頂点)と上書き列(8 B)。
					float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					for (const StaticMeshVertex& x : mesh.vertices)
					{
						for (uint32_t k = 0; k < 3; ++k)
						{
							boundsMin[k] = std::min(boundsMin[k], x.position[k]);
							boundsMax[k] = std::max(boundsMax[k], x.position[k]);
						}
					}
					const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
					const auto encodedSize = [&](const std::vector<std::byte>& stream, const size_t stride)
					{
						if (stream.empty())
						{
							return static_cast<size_t>(0);
						}
						std::vector<unsigned char> buffer(meshopt_encodeVertexBufferBound(stream.size() / stride, stride));
						return meshopt_encodeVertexBuffer(buffer.data(), buffer.size(), stream.data(), stream.size() / stride, stride);
					};
					std::vector<std::byte> packedAll(mesh.vertices.size() * kPackedMeshVertexStride), packedBase{};
					for (size_t v = 0; v < mesh.vertices.size(); ++v)
					{
						PackMeshVertex(mesh.vertices[v], quant, packedAll.data() + v * kPackedMeshVertexStride);
						if (v < sourceVertices || normalOnlyOf[v] == UINT32_MAX)
						{
							packedBase.insert(packedBase.end(), packedAll.begin() + static_cast<ptrdiff_t>(v * kPackedMeshVertexStride),
								packedAll.begin() + static_cast<ptrdiff_t>((v + 1) * kPackedMeshVertexStride));
						}
					}
					const size_t encodedAll{ encodedSize(packedAll, kPackedMeshVertexStride) };
					const size_t encodedBase{ encodedSize(packedBase, kPackedMeshVertexStride) };
					const size_t encodedOverride{ encodedSize(overrideStream, 8) };
					std::printf("  [a51ns] %s %s | lod0 %zu appended %zu: normal-only %zu new %zu | bytes current %zu (verts %zu) sparse %zu (verts %zu + override %zu B: %zu entries in %zu / %zu clusters) "
								"dense %zu | refs+tris %zu headers %zu | encoded verts current %zu base %zu override %zu\n",
						name.c_str(), fullVariant.c_str(), sourceVertices, mesh.vertices.size() - sourceVertices, normalOnly, fresh, bytesCurrent, mesh.vertices.size(), bytesSparse, baseVertices,
						sparseBytes, overrideEntries, clustersWithOverride, mesh.meshlets.size(), bytesDense, refsAndTriangles, clusterHeaders, encodedAll, encodedBase, encodedOverride);
					// 法線を oct16 で量子化した切り口の OBJ(量子化の陰影差の計測用。現行の形式も同じ量子化なので「上書きの形式に固有の誤差」ではない)。
					RenderMeshData quantized{ mesh };
					for (StaticMeshVertex& x : quantized.vertices)
					{
						int16_t packedNormal[2]{};
						EncodeOctNormalSnorm16(x.normal, packedNormal);
						DecodeOctNormalSnorm16(packedNormal, x.normal);
					}
					WriteObj(savedDir / ("a19dag_" + name + "_" + fullVariant + "_q.obj"), quantized, cut);
				}
				for (size_t level = 1; level < diagnostics.levels.size(); ++level)
				{
					const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[level] };
					std::printf("  L%zu groups %llu progressed %llu carried(small %llu, no progress %llu, empty %llu) | tris in %llu target %llu simplified %llu "
								"pruned %llu final %llu | sloppy %llu | stalled edges: locked %llu link %llu lockedEdge %llu placement %llu | positions %llu groupBorder %llu nonManifoldLocked %llu relaxed %llu carry %llu\n",
						level, d.groups, d.groupsProgressed, d.groupsCarriedTooSmall, d.groupsCarriedNoProgress, d.groupsCarriedEmptyEmit, d.inputTriangles,
						d.targetTriangles, d.simplifiedTriangles, d.prunedTriangles, d.finalTriangles, d.groupsSloppyAdopted, d.hoppeStalledEdges[0],
						d.hoppeStalledEdges[1], d.hoppeStalledEdges[2], d.hoppeStalledEdges[3], d.uniquePositions, d.lockedGroupBorder, d.hoppeNonManifoldLocked, d.hoppeRelaxedGroups, d.hoppeCarryGroups);
					if (d.groupsVertexUpdated > 0 && options.simplifier == MeshletSimplifier::Hoppe)
					{
						// §21: 属性の重みの尺度(グループの平均)。入力から決めた値と実際に使った値(w1 / 持ち越しでは LOD0 全体の値)。
						const double groupCount{ static_cast<double>(d.groupsVertexUpdated) };
						std::printf("  [a21w] L%zu meanEdge input %.5g used %.5g | uvDensity input %.5g used %.5g\n", level, d.hoppeInputMeanEdgeSum / groupCount,
							d.hoppeUsedMeanEdgeSum / groupCount, d.hoppeInputUvDensitySum / groupCount, d.hoppeUsedUvDensitySum / groupCount);
					}
					if (d.attributeResolveCorners > 0)
					{
						// §51: 取り直し / Refit で足した頂点の内訳(共有の分割で増えた組 / 既にある頂点と 1° 未満で一致した組 = reuseExisting でなければ無駄な複製 / 実際に再利用した組)。
						std::printf("  [a51lv] L%zu corners %llu appended %llu split %llu matchedExisting %llu reusedExisting %llu\n", level, d.attributeResolveCorners,
							d.attributeResolveAppendedVertices, d.attributeResolveSplitVertices, d.attributeResolveMatchedExisting, d.attributeResolveReusedExisting);
					}
					if (d.lod0RangeExpectedTriangles > 0)
					{
						// §24: この段に入ったクラスタの LOD0 の範囲(和 / 重複 / LOD0 の三角形数)。
						std::printf("  [a24rng] L%zu lod0 range %llu dup %llu expected %llu | stepError mean %.5g max %.5g groupError max %.5g\n", level,
							d.lod0RangeTriangles, d.lod0RangeDuplicateTriangles, d.lod0RangeExpectedTriangles,
							d.groupsProgressed > 0 ? d.stepErrorSum / static_cast<double>(d.groupsProgressed) : 0.0, static_cast<double>(d.stepErrorMax),
							static_cast<double>(d.groupErrorMax));
					}
				}
				std::fflush(stdout);
				WriteObj(savedDir / ("a19dag_" + name + "_" + fullVariant + ".obj"), mesh, cut);
				if (sweepCuts)
				{
					const auto indicesOf = [&](const std::vector<uint32_t>& clusters)
					{
						std::vector<uint32_t> out{};
						for (const uint32_t m : clusters)
						{
							const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
							for (uint32_t t = 0; t < triangleCountOf(meshlet); ++t)
							{
								const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
								for (uint32_t k = 0; k < 3; ++k)
								{
									out.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
								}
							}
						}
						return out;
					};
					std::vector<uint32_t> sweep{};
					cutAt(0.8, sweep);
					WriteObj(savedDir / ("a19dag_" + name + "@T08_" + fullVariant + ".obj"), mesh, indicesOf(sweep));
					for (const uint32_t percent : { 40u, 50u, 60u, 70u, 85u, 100u, 120u })
					{
						const uint64_t goal{ targetTriangles * percent / 100u };
						// T を上げると三角形は減る。goal 以下になる最小の T を二分探索する。
						double low{ 1.0e-4 }, high{ 1.0e4 };
						for (uint32_t i = 0; i < 80; ++i)
						{
							const double mid{ std::sqrt(low * high) };
							(cutAt(mid, sweep) > goal ? low : high) = mid;
						}
						const uint64_t got{ cutAt(high, sweep) };
						std::printf("[a39sweep] %s %s | %u%% goal %llu -> %llu tris / %zu cl at T %.4g\n", name.c_str(), fullVariant.c_str(), percent, goal, got,
							sweep.size(), high);
						WriteObj(savedDir / ("a19dag_" + name + "@" + std::to_string(percent) + "_" + fullVariant + ".obj"), mesh, indicesOf(sweep));
					}
					std::fflush(stdout);
				}
				// §21: 段の切り口(LOD 選択の誤差に依らない): 作られた段 ≤ L < 親の段 のクラスタ(LOD0 = 0、根の親 = ∞)。三角形数が目標に
				// 最も近い(比の対数で)段を a19lvl_<名前>_<変種>.obj に書く。簡約の質だけを、選択の誤差の配分と切り離して比べる。
				{
					const auto createdLevelOf = [&](const uint32_t m) -> uint32_t
					{
						const uint32_t group{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
						return group == kNoMeshletDagGroup ? 0u : mesh.dagGroups[group].level + 1u;
					};
					const auto parentLevelOf = [&](const uint32_t m) -> uint32_t
					{
						const uint32_t group{ m < mesh.meshletGroup.size() ? mesh.meshletGroup[m] : kNoMeshletDagGroup };
						return group == kNoMeshletDagGroup ? UINT32_MAX : mesh.dagGroups[group].level + 1u;
					};
					uint32_t maxLevel{ 0 };
					for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
					{
						maxLevel = std::max(maxLevel, createdLevelOf(m));
					}
					uint32_t bestLevel{ 0 };
					double bestRatio{ DBL_MAX };
					std::vector<uint64_t> trianglesOfLevel(static_cast<size_t>(maxLevel) + 1u, 0);
					for (uint32_t level = 0; level <= maxLevel; ++level)
					{
						for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
						{
							if (createdLevelOf(m) <= level && level < parentLevelOf(m))
							{
								trianglesOfLevel[level] += triangleCountOf(mesh.meshlets[m]);
							}
						}
						const double ratio{ std::fabs(std::log(static_cast<double>(std::max<uint64_t>(trianglesOfLevel[level], 1)) / static_cast<double>(targetTriangles))) };
						if (ratio < bestRatio)
						{
							bestRatio = ratio;
							bestLevel = level;
						}
					}
					std::vector<uint32_t> levelCut{};
					for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
					{
						if (createdLevelOf(m) <= bestLevel && bestLevel < parentLevelOf(m))
						{
							const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
							for (uint32_t t = 0; t < triangleCountOf(meshlet); ++t)
							{
								const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
								for (uint32_t k = 0; k < 3; ++k)
								{
									levelCut.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
								}
							}
						}
					}
					std::printf("[a21lvl] %s %s | level %u -> %zu tris, cut-unique %zu | levels:", name.c_str(), fullVariant.c_str(), bestLevel, levelCut.size() / 3,
						UniqueCount(levelCut));
					for (uint32_t level = 0; level <= maxLevel; ++level)
					{
						std::printf(" L%u=%llu", level, trianglesOfLevel[level]);
					}
					std::printf("\n");
					std::fflush(stdout);
					WriteObj(savedDir / ("a19lvl_" + name + "_" + fullVariant + ".obj"), mesh, levelCut);
					// §52.5: 段ごとの固定(グループ境界)の割合と、段 bestLevel−1 の切り口を「段 bestLevel を作るグループ」ごとに分けた OBJ
					// (a19grp_<名前>_<変種>.obj。`g <グループ番号>` の区切り)。Python 側でグループ境界の辺・固定頂点・境界からの距離の帯を変種ごとに出す。
					std::printf("[a52lvl] %s %s | locked group border by level:", name.c_str(), fullVariant.c_str());
					for (size_t level = 1; level < diagnostics.levels.size(); ++level)
					{
						const MeshletBuildLevelDiagnostics& ld{ diagnostics.levels[level] };
						std::printf(" L%zu=%llu/%llu", level, ld.lockedGroupBorder, ld.uniquePositions);
					}
					std::printf("\n");
					std::fflush(stdout);
					if (bestLevel >= 1)
					{
						std::map<uint32_t, std::vector<uint32_t>> trianglesByGroup{};
						for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
						{
							if (!(createdLevelOf(m) <= bestLevel - 1 && bestLevel - 1 < parentLevelOf(m)))
							{
								continue;
							}
							const uint32_t group{ m < mesh.meshletGroup.size() ? mesh.meshletGroup[m] : kNoMeshletDagGroup };
							const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
							std::vector<uint32_t>& tris{ trianglesByGroup[group] };
							for (uint32_t t = 0; t < triangleCountOf(meshlet); ++t)
							{
								const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
								for (uint32_t k = 0; k < 3; ++k)
								{
									tris.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
								}
							}
						}
						std::ofstream obj{ savedDir / ("a19grp_" + name + "_" + fullVariant + ".obj") };
						for (const StaticMeshVertex& vertex : mesh.vertices)
						{
							obj << "v " << vertex.position[0] << " " << vertex.position[1] << " " << vertex.position[2] << "\n";
						}
						for (const auto& [group, tris] : trianglesByGroup)
						{
							obj << "g " << group << "\n";
							for (size_t t = 0; t + 2 < tris.size(); t += 3)
							{
								obj << "f " << (tris[t] + 1) << " " << (tris[t + 1] + 1) << " " << (tris[t + 2] + 1) << "\n";
							}
						}
					}
				}
			}
		}
	}

	// §47(MeshletCookQuality.md): 合成の板(§22 の実験 1 と同じ仕様 = 2 m・128×128・波長 16 セル。位置は平らで法線だけ傾く 5° / 15° / 40°、
	// 位置の凹凸 5° / 15°、平ら)を build し、根の誤差と根になる距離(1080p・縦 58.7155°・真上から)を出す = 法線の項の係数の較正の目標値。
	// Samples/Sandbox/Saved/MeshletNormalCalibRequest.txt(任意)の各行が変種(DagMatchCut と同じ書き方: "V3" / "H..." + 修飾
	// "+Lz+Zn<k>+Zq<q>+Mx+G<n>")。無ければ V3 と H(既定)。計測用(合否なし)。
	namespace normal_calib
	{
		[[nodiscard]] RenderMeshData MakePlate(const uint32_t cells, const float size, const float tiltDegrees, const bool geometry)
		{
			RenderMeshData mesh{};
			const float k{ Math::TwoPi / (size * 16.0f / static_cast<float>(cells)) };
			const float t{ std::tan(Math::DegreesToRadians(tiltDegrees)) };
			const float amplitude{ geometry ? t / k : 0.0f };
			for (uint32_t z = 0; z <= cells; ++z)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					const float px{ -0.5f * size + size * static_cast<float>(x) / static_cast<float>(cells) };
					const float pz{ -0.5f * size + size * static_cast<float>(z) / static_cast<float>(cells) };
					StaticMeshVertex v{};
					v.position[0] = px;
					v.position[1] = amplitude * std::sin(k * px) * std::sin(k * pz);
					v.position[2] = pz;
					const float gx{ std::cos(k * px) * std::sin(k * pz) }, gz{ std::sin(k * px) * std::cos(k * pz) };
					const float nx{ -t * gx }, nz{ -t * gz };
					const float nl{ std::sqrt(nx * nx + 1.0f + nz * nz) };
					v.normal[0] = geometry ? 0.0f : nx / nl;
					v.normal[1] = geometry ? 1.0f : 1.0f / nl;
					v.normal[2] = geometry ? 0.0f : nz / nl;
					v.uv[0] = static_cast<float>(x) / static_cast<float>(cells);
					v.uv[1] = static_cast<float>(z) / static_cast<float>(cells);
					v.tangent[0] = v.tangent[3] = 1.0f;
					mesh.vertices.push_back(v);
				}
			}
			const auto vertexAt{ [&](const uint32_t x, const uint32_t z) { return z * (cells + 1) + x; } };
			for (uint32_t z = 0; z < cells; ++z)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ vertexAt(x, z) }, i10{ vertexAt(x + 1, z) }, i01{ vertexAt(x, z + 1) }, i11{ vertexAt(x + 1, z + 1) };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i11, i00, i11, i10 });
				}
			}
			if (geometry)
			{
				// gen.py と同じ: 面法線(面積重み)の和を頂点法線にする。
				std::vector<std::array<double, 3>> sum(mesh.vertices.size(), std::array<double, 3>{ 0.0, 0.0, 0.0 });
				for (size_t tri = 0; tri + 2 < mesh.indices.size(); tri += 3)
				{
					const float* a{ mesh.vertices[mesh.indices[tri]].position };
					const float* b{ mesh.vertices[mesh.indices[tri + 1]].position };
					const float* c{ mesh.vertices[mesh.indices[tri + 2]].position };
					const double e1[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
					const double n[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
					for (uint32_t corner = 0; corner < 3; ++corner)
					{
						for (uint32_t axis = 0; axis < 3; ++axis)
						{
							sum[mesh.indices[tri + corner]][axis] += n[axis];
						}
					}
				}
				for (size_t v = 0; v < mesh.vertices.size(); ++v)
				{
					const double l{ std::sqrt(sum[v][0] * sum[v][0] + sum[v][1] * sum[v][1] + sum[v][2] * sum[v][2]) };
					for (uint32_t axis = 0; axis < 3; ++axis)
					{
						mesh.vertices[v].normal[axis] = static_cast<float>(sum[v][axis] / std::max(l, 1.0e-30));
					}
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ -0.5f * size, -amplitude, -0.5f * size };
			mesh.boundsMax = Vector3f{ 0.5f * size, amplitude, 0.5f * size };
			RecomputeTangentsMikkTSpace(mesh);
			return mesh;
		}
	}

	TEST(MeshletNormalCalibration, DISABLED_SyntheticPlates)
	{
		using namespace hoppe_audit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::vector<std::string> variants{};
		if (std::ifstream request{ savedDir / "MeshletNormalCalibRequest.txt" }; request.good())
		{
			std::string line{};
			while (std::getline(request, line))
			{
				if (!line.empty() && line[0] != '#')
				{
					variants.push_back(line);
				}
			}
		}
		if (variants.empty())
		{
			variants = { "V3", "H" };
		}
		struct Plate final
		{
			const char* name;
			float tilt;
			bool geometry;
		};
		constexpr std::array<Plate, 6> plates{ Plate{ "flat", 0.0f, false }, Plate{ "nb5", 5.0f, false }, Plate{ "nb15", 15.0f, false },
			Plate{ "nb40", 40.0f, false }, Plate{ "gb5", 5.0f, true }, Plate{ "gb15", 15.0f, true } };
		const double lodScale{ 0.5 * 1080.0 / std::tan(static_cast<double>(Math::DegreesToRadians(0.5f * 58.7155f))) };
		constexpr std::array<double, 4> ueDistances{ 2.4, 3.7, 7.3, 22.0 }; // §22.2 の表の列
		for (const std::string& fullVariant : variants)
		{
			for (const Plate& plate : plates)
			{
				RenderMeshData mesh{ normal_calib::MakePlate(128, 2.0f, plate.tilt, plate.geometry) };
				MeshletBuildDiagnostics diagnostics{};
				MeshletBuildOptions options{};
				options.diagnostics = &diagnostics;
				std::string variant{};
				bool valid{ true };
				{
					std::istringstream modifiers{ fullVariant };
					std::string modifier{};
					std::getline(modifiers, variant, '+');
					while (std::getline(modifiers, modifier, '+'))
					{
						// cook と共有する印(R / F0 / X / L / S。§51.12 ApplyMeshletBuildVariantToken)を先に当てる。H / V3 は先頭の変種で決めるのでここには来ない。
						if (modifier != "H" && modifier != "V3" && ApplyMeshletBuildVariantToken(options, modifier))
						{
							continue;
						}
						if (modifier.size() > 1 && modifier[0] == 'G')
						{
							options.groupTargetClusters = static_cast<uint32_t>(std::stoul(modifier.substr(1)));
						}
						else if (modifier == "Lz")
						{
							options.lodErrorSource = MeshletLodErrorSource::Lod0Sampled;
						}
						else if (modifier == "Mx")
						{
							options.groupErrorMax = true;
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
							ADD_FAILURE() << "不明な修飾 " << modifier;
							valid = false;
						}
					}
				}
				if (!variant.empty() && variant[0] == 'H')
				{
					options.simplifier = MeshletSimplifier::Hoppe;
					options.hoppe = ParseHoppeVariant(variant);
				}
				else if (variant != "V3")
				{
					ADD_FAILURE() << "不明な変種 " << variant;
					valid = false;
				}
				if (!valid)
				{
					continue;
				}
				BuildMeshlets(mesh, options);
				const auto triangleCountOf = [](const StaticMeshMeshlet& meshlet) { return (meshlet.counts >> 8) & 0xFFu; };
				// 根 = 親の無いクラスタ。根の誤差 = その最大。根になる距離 D = 誤差 × lodScale ÷ T + 半径(真上から、球面までの距離で割る)。
				float rootError{ 0.0f }, rootRadius{ 0.0f };
				uint64_t rootTriangles{ 0 };
				uint32_t rootClusters{ 0 };
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
					if (cull.parentError > 1.0e30f)
					{
						++rootClusters;
						rootTriangles += triangleCountOf(mesh.meshlets[m]);
						if (cull.lodError >= rootError)
						{
							rootError = cull.lodError;
							rootRadius = cull.lodRadius;
						}
					}
				}
				const double centerX{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()) };
				const double centerY{ 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()) };
				const double centerZ{ 0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
				const auto trianglesAt = [&](const double distance, const double threshold)
				{
					const double camera[3]{ centerX, centerY + distance, centerZ };
					const auto project = [&](const float* c, const float radius, const float error)
					{
						const double dx{ c[0] - camera[0] }, dy{ c[1] - camera[1] }, dz{ c[2] - camera[2] };
						return error * lodScale / std::max(std::sqrt(dx * dx + dy * dy + dz * dz) - radius, 1.0e-3);
					};
					uint64_t triangles{ 0 };
					for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
					{
						const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
						const bool root{ cull.parentError > 1.0e30f };
						if (project(cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold
							&& (root || project(cull.parentCenter, cull.parentRadius, cull.parentError) > threshold))
						{
							triangles += triangleCountOf(mesh.meshlets[m]);
						}
					}
					return triangles;
				};
				std::printf("[a47plate] %s %s | lod0 %zu tris | root clusters %u tris %llu error %.6g radius %.4g | rootD(T0.8) %.2f m rootD(T1) %.2f m | tris@",
					fullVariant.c_str(), plate.name, mesh.indices.size() / 3, rootClusters, static_cast<uint64_t>(rootTriangles),
					static_cast<double>(rootError), static_cast<double>(rootRadius), static_cast<double>(rootError) * lodScale / 0.8 + rootRadius,
					static_cast<double>(rootError) * lodScale / 1.0 + rootRadius);
				for (const double distance : ueDistances)
				{
					std::printf(" %gm=%llu", distance, static_cast<uint64_t>(trianglesAt(distance, 0.8)));
				}
				// 掃引(0.5 × 1.25^i)で根の三角形数になる最小の D(T 0.8)。
				double sweptRootDistance{ 0.0 };
				for (uint32_t i = 0; i < 40; ++i)
				{
					const double distance{ 0.5 * std::pow(1.25, static_cast<double>(i)) };
					if (trianglesAt(distance, 0.8) <= rootTriangles)
					{
						sweptRootDistance = distance;
						break;
					}
				}
				std::printf(" | sweptRootD(T0.8) %.3g m\n", sweptRootDistance);
				for (size_t level = 0; level < diagnostics.levels.size(); ++level)
				{
					const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[level] };
					std::printf("[a47lvl] %s %s L%zu groups %llu final %llu | step max %.6g group max %.6g | src simplify %llu edgeCapped %llu sloppy %llu prune %llu other %llu | hoppe shape %.6g attr %.6g\n",
						fullVariant.c_str(), plate.name, level, static_cast<uint64_t>(d.groupsProgressed), static_cast<uint64_t>(d.finalTriangles),
						static_cast<double>(d.stepErrorMax), static_cast<double>(d.groupErrorMax), static_cast<uint64_t>(d.stepErrorFromSimplify),
						static_cast<uint64_t>(d.stepErrorEdgeCapped), static_cast<uint64_t>(d.stepErrorFromSloppy),
						static_cast<uint64_t>(d.stepErrorFromPrune), static_cast<uint64_t>(d.stepErrorOther), d.hoppeShapeErrorMax, d.hoppeAttributeErrorMax);
				}
				std::fflush(stdout);
			}
		}
	}

	// §50: 縮約候補の順位を画像差で決める実験(HoppeRankingHook)。候補の辺・配置・属性の解き直し・境界の固定は Hoppe のまま、選ぶ順だけ変える。
	// 点数 = 元メッシュとの画像差(固定: 正射影 14 方向(軸 6 + 角 8)、192² の格子、視点に相対な平行光 3 本の Lambert(重み 0.5 / 0.3 / 0.2)、
	// 両方が覆う画素は |陰影の差|、片方だけ覆う画素は 1.0、和 ÷ 元メッシュの被覆画素数)。評価は選択に使わない別の視点集合(フィボナッチ球 20 方向)でも取る。
	namespace hoppe_rank
	{
		struct Soup final
		{
			std::vector<float> positions{};
			std::vector<float> normals{};
			std::vector<uint32_t> indices{};
		};

		[[nodiscard]] Soup SoupOf(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			Soup soup{};
			soup.positions.reserve(mesh.vertices.size() * 3);
			soup.normals.reserve(mesh.vertices.size() * 3);
			for (const StaticMeshVertex& v : mesh.vertices)
			{
				soup.positions.insert(soup.positions.end(), { v.position[0], v.position[1], v.position[2] });
				soup.normals.insert(soup.normals.end(), { v.normal[0], v.normal[1], v.normal[2] });
			}
			soup.indices = indices;
			return soup;
		}

		[[nodiscard]] Soup SoupOf(const HoppePreviewMesh& preview)
		{
			return Soup{ preview.positions, preview.normals, preview.indices };
		}

		using V3 = std::array<double, 3>;
		[[nodiscard]] V3 Sub(const V3& a, const V3& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
		[[nodiscard]] double Dot(const V3& a, const V3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
		[[nodiscard]] V3 Cross(const V3& a, const V3& b) { return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; }
		[[nodiscard]] V3 Norm(const V3& a)
		{
			const double l{ std::sqrt(Dot(a, a)) };
			return l > 0.0 ? V3{ a[0] / l, a[1] / l, a[2] / l } : V3{ 0.0, 0.0, 1.0 };
		}

		struct View final
		{
			V3 d{}; // 視線(カメラ → 物)
			V3 u{};
			V3 v{};
			std::array<V3, 3> lights{};
		};

		[[nodiscard]] View MakeView(const V3& dir)
		{
			View view{};
			view.d = Norm(dir);
			const V3 helper{ std::abs(view.d[1]) < 0.9 ? V3{ 0.0, 1.0, 0.0 } : V3{ 1.0, 0.0, 0.0 } };
			view.u = Norm(Cross(helper, view.d));
			view.v = Cross(view.d, view.u);
			const V3 toEye{ -view.d[0], -view.d[1], -view.d[2] };
			view.lights = { Norm(toEye), Norm({ toEye[0] + view.u[0], toEye[1] + view.u[1], toEye[2] + view.u[2] }),
				Norm({ toEye[0] + view.v[0], toEye[1] + view.v[1], toEye[2] + view.v[2] }) };
			return view;
		}

		[[nodiscard]] std::vector<View> SelectionViews()
		{
			std::vector<View> views{};
			for (const V3& d : { V3{ 1, 0, 0 }, V3{ -1, 0, 0 }, V3{ 0, 1, 0 }, V3{ 0, -1, 0 }, V3{ 0, 0, 1 }, V3{ 0, 0, -1 } })
			{
				views.push_back(MakeView(d));
			}
			for (int32_t x = -1; x <= 1; x += 2)
			{
				for (int32_t y = -1; y <= 1; y += 2)
				{
					for (int32_t z = -1; z <= 1; z += 2)
					{
						views.push_back(MakeView({ static_cast<double>(x), static_cast<double>(y), static_cast<double>(z) }));
					}
				}
			}
			return views;
		}

		[[nodiscard]] std::vector<View> EvaluationViews(const uint32_t count)
		{
			std::vector<View> views{};
			const double golden{ Math::Pi * (3.0 - std::sqrt(5.0)) };
			for (uint32_t i = 0; i < count; ++i)
			{
				const double y{ 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(count) };
				const double r{ std::sqrt(std::max(0.0, 1.0 - y * y)) };
				const double a{ golden * static_cast<double>(i) + 0.37 }; // 軸・角の方向と重ならないよう位相をずらす
				views.push_back(MakeView({ r * std::cos(a), y, r * std::sin(a) }));
			}
			return views;
		}

		struct Frame final
		{
			V3 center{};
			double radius{ 1.0 };
			uint32_t size{ 192 };
		};

		[[nodiscard]] Frame FrameOf(const Soup& soup, const uint32_t size)
		{
			Frame frame{};
			frame.size = size;
			V3 lo{ DBL_MAX, DBL_MAX, DBL_MAX }, hi{ -DBL_MAX, -DBL_MAX, -DBL_MAX };
			for (size_t i = 0; i + 2 < soup.positions.size(); i += 3)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					lo[k] = std::min(lo[k], static_cast<double>(soup.positions[i + k]));
					hi[k] = std::max(hi[k], static_cast<double>(soup.positions[i + k]));
				}
			}
			frame.center = { (lo[0] + hi[0]) * 0.5, (lo[1] + hi[1]) * 0.5, (lo[2] + hi[2]) * 0.5 };
			frame.radius = std::max(1.0e-6, std::sqrt(Dot(Sub(hi, lo), Sub(hi, lo))) * 0.5);
			return frame;
		}

		// 1 方向の陰影の画(背景 = -1)。深度テスト付き(画素中心・辺の上は内側・向きは問わない。法線は重心補間して視点側へ向ける)。
		void Render(const Soup& soup, const Frame& frame, const View& view, std::vector<float>& shade)
		{
			const uint32_t n{ frame.size };
			shade.assign(static_cast<size_t>(n) * n, -1.0f);
			std::vector<float> depth(static_cast<size_t>(n) * n, FLT_MAX);
			const double scale{ static_cast<double>(n) / (2.0 * frame.radius) };
			const size_t vertexCount{ soup.positions.size() / 3 };
			std::vector<double> sx(vertexCount), sy(vertexCount), sz(vertexCount);
			for (size_t i = 0; i < vertexCount; ++i)
			{
				const V3 p{ Sub({ soup.positions[i * 3], soup.positions[i * 3 + 1], soup.positions[i * 3 + 2] }, frame.center) };
				sx[i] = (Dot(p, view.u) + frame.radius) * scale;
				sy[i] = (Dot(p, view.v) + frame.radius) * scale;
				sz[i] = Dot(p, view.d);
			}
			for (size_t t = 0; t + 2 < soup.indices.size(); t += 3)
			{
				const uint32_t i0{ soup.indices[t] }, i1{ soup.indices[t + 1] }, i2{ soup.indices[t + 2] };
				const double x0{ sx[i0] }, y0{ sy[i0] }, x1{ sx[i1] }, y1{ sy[i1] }, x2{ sx[i2] }, y2{ sy[i2] };
				const double area{ (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0) };
				if (std::abs(area) < 1.0e-12)
				{
					continue;
				}
				const int32_t minX{ std::max(0, static_cast<int32_t>(std::floor(std::min({ x0, x1, x2 })))) };
				const int32_t maxX{ std::min(static_cast<int32_t>(n) - 1, static_cast<int32_t>(std::ceil(std::max({ x0, x1, x2 })))) };
				const int32_t minY{ std::max(0, static_cast<int32_t>(std::floor(std::min({ y0, y1, y2 })))) };
				const int32_t maxY{ std::min(static_cast<int32_t>(n) - 1, static_cast<int32_t>(std::ceil(std::max({ y0, y1, y2 })))) };
				const double inv{ 1.0 / area };
				for (int32_t y = minY; y <= maxY; ++y)
				{
					const double py{ static_cast<double>(y) + 0.5 };
					for (int32_t x = minX; x <= maxX; ++x)
					{
						const double px{ static_cast<double>(x) + 0.5 };
						const double w0{ ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * inv };
						const double w1{ ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * inv };
						const double w2{ 1.0 - w0 - w1 };
						if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0)
						{
							continue;
						}
						const double z{ w0 * sz[i0] + w1 * sz[i1] + w2 * sz[i2] };
						float& zAt{ depth[static_cast<size_t>(y) * n + static_cast<size_t>(x)] };
						if (static_cast<float>(z) >= zAt)
						{
							continue;
						}
						zAt = static_cast<float>(z);
						V3 nrm{};
						for (uint32_t k = 0; k < 3; ++k)
						{
							nrm[k] = w0 * soup.normals[i0 * 3 + k] + w1 * soup.normals[i1 * 3 + k] + w2 * soup.normals[i2 * 3 + k];
						}
						nrm = Norm(nrm);
						if (Dot(nrm, view.d) > 0.0)
						{
							nrm = { -nrm[0], -nrm[1], -nrm[2] };
						}
						const double value{ 0.5 * std::max(0.0, Dot(nrm, view.lights[0])) + 0.3 * std::max(0.0, Dot(nrm, view.lights[1]))
							+ 0.2 * std::max(0.0, Dot(nrm, view.lights[2])) };
						shade[static_cast<size_t>(y) * n + static_cast<size_t>(x)] = static_cast<float>(value);
					}
				}
			}
		}

		struct Reference final
		{
			Frame frame{};
			std::vector<View> views{};
			std::vector<std::vector<float>> shade{};
			double coveredPixels{ 0.0 };
		};

		[[nodiscard]] Reference MakeReference(const Soup& soup, const std::vector<View>& views, const uint32_t size)
		{
			Reference reference{};
			reference.frame = FrameOf(soup, size);
			reference.views = views;
			reference.shade.resize(views.size());
			for (size_t i = 0; i < views.size(); ++i)
			{
				Render(soup, reference.frame, views[i], reference.shade[i]);
				for (const float s : reference.shade[i])
				{
					reference.coveredPixels += s >= 0.0f ? 1.0 : 0.0;
				}
			}
			reference.coveredPixels = std::max(1.0, reference.coveredPixels);
			return reference;
		}

		[[nodiscard]] double Score(const Reference& reference, const Soup& soup)
		{
			double sum{ 0.0 };
			std::vector<float> shade{};
			for (size_t i = 0; i < reference.views.size(); ++i)
			{
				Render(soup, reference.frame, reference.views[i], shade);
				const std::vector<float>& ref{ reference.shade[i] };
				for (size_t p = 0; p < shade.size(); ++p)
				{
					const bool a{ ref[p] >= 0.0f }, b{ shade[p] >= 0.0f };
					if (a && b)
					{
						sum += std::abs(static_cast<double>(ref[p]) - static_cast<double>(shade[p]));
					}
					else if (a != b)
					{
						sum += 1.0;
					}
				}
			}
			return sum / reference.coveredPixels;
		}

		struct HookContext final
		{
			const Reference* reference{ nullptr };
			uint64_t calls{ 0 };
			bool sizesOk{ true };
		};

		[[nodiscard]] double EvaluatePreview(void* const context, const HoppePreviewMesh& preview)
		{
			HookContext& ctx{ *static_cast<HookContext*>(context) };
			++ctx.calls;
			if (preview.indices.empty())
			{
				ctx.sizesOk = false;
			}
			return Score(*ctx.reference, SoupOf(preview));
		}

		[[nodiscard]] double ConstantScore(void* const context, const HoppePreviewMesh& preview)
		{
			HookContext& ctx{ *static_cast<HookContext*>(context) };
			++ctx.calls;
			if (preview.indices.empty())
			{
				ctx.sizesOk = false;
			}
			return 1.0;
		}
	}

	// 順位フックは evaluate が無い(または同点)なら既定と同じ結果で、試しは本体の状態を変えない(写しに適用)。
	TEST(MeshletHoppeRank, HookWithoutEvaluatorMatchesDefault)
	{
		using namespace hoppe_rank;
		RenderMeshData mesh{ normal_calib::MakePlate(24, 2.0f, 15.0f, true) };
		std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
		const std::vector<unsigned char> lock(mesh.vertices.size(), 0);
		const HoppeSimplifySettings settings{};
		const size_t target{ mesh.indices.size() / 4 / 3 * 3 };
		RenderMeshData meshA{ mesh }, meshB{ mesh }, meshC{ mesh };
		std::vector<uint32_t> remapA{ remap }, remapB{ remap }, remapC{ remap };
		const HoppeSimplifyResult base{ SimplifyHoppe(meshA, remapA, lock, mesh.indices, settings, target) };
		HoppeRankingHook hook{};
		hook.candidates = 8;
		hook.startIndexCount = SIZE_MAX;
		const HoppeSimplifyResult nullEval{ SimplifyHoppe(meshB, remapB, lock, mesh.indices, settings, target, nullptr, &hook) };
		HookContext ctx{};
		hook.evaluate = &ConstantScore;
		hook.context = &ctx;
		hook.outEvaluations = &ctx.calls;
		const HoppeSimplifyResult constEval{ SimplifyHoppe(meshC, remapC, lock, mesh.indices, settings, target, nullptr, &hook) };
		ASSERT_GT(base.indices.size(), 0u);
		EXPECT_LE(base.indices.size(), target);
		EXPECT_EQ(base.indices, nullEval.indices);
		EXPECT_EQ(base.indices, constEval.indices);
		EXPECT_EQ(base.error, nullEval.error);
		EXPECT_EQ(base.error, constEval.error);
		EXPECT_EQ(base.appendedVertices, constEval.appendedVertices);
		EXPECT_EQ(meshA.vertices.size(), meshC.vertices.size());
		EXPECT_GT(ctx.calls, 0u); // 試しは行われた(その上で結果が同じ = 本体は変わっていない)
		EXPECT_TRUE(ctx.sizesOk);
		// 写しの頂点は mesh へ足されない(足すのは Emit だけ)。
		for (size_t i = 0; i < meshA.vertices.size(); ++i)
		{
			EXPECT_EQ(0, std::memcmp(&meshA.vertices[i], &meshC.vertices[i], sizeof(StaticMeshVertex))) << i;
		}
	}

	// 計測(合否なし): Samples/Sandbox/Saved/MeshletHoppeRankRequest.txt の各行「<guid> <三角形数> <名前> <候補数 N> <開始倍率> [<変種>]」について、
	// 既定の順(変種。省略 = H)と画像差の順位(N 本、残り index 数が 目標 × 開始倍率 以下から)で全体 1 回の簡約を行い、選択視点(14)と評価視点(20)の
	// 点数・評価回数・時間を印字し、OBJ(a50_<名前>_<変種>_{base,rank}.obj)を書く。null の evaluate で既定と一致することも確かめる。
	TEST(MeshletHoppeRank, DISABLED_RankByImage)
	{
		using namespace hoppe_rank;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletHoppeRankRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletHoppeRankRequest.txt が無い";
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string guid{}, name{}, variant{ "H" };
			uint64_t targetTriangles{ 0 };
			uint32_t candidates{ 0 };
			double startFactor{ 4.0 };
			if (!(fields >> guid >> targetTriangles >> name >> candidates >> startFactor))
			{
				continue;
			}
			fields >> variant;
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			RenderMeshData mesh{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, mesh));
			std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
			const std::vector<unsigned char> lock{ hoppe_audit::SubmeshBorderLock(mesh, remap) };
			const HoppeSimplifySettings settings{ hoppe_audit::ParseHoppeVariant(variant) };
			const size_t targetIndexCount{ static_cast<size_t>(targetTriangles) * 3 };
			const Soup original{ SoupOf(mesh, mesh.indices) };
			const PlatformInstant refStart{ PlatformInstant::Now() };
			const Reference selection{ MakeReference(original, SelectionViews(), 192) };
			const Reference evaluation{ MakeReference(original, EvaluationViews(20), 192) };
			const double refSeconds{ static_cast<double>(PlatformInstant::Now().DurationSince(refStart).AsNanoSeconds()) * 1.0e-9 };
			std::printf("[a50] %s %s target %llu | source %zu tris | reference renders %.2f s\n", name.c_str(), variant.c_str(), targetTriangles, mesh.indices.size() / 3, refSeconds);
			// 既定の順。
			RenderMeshData meshBase{ mesh };
			std::vector<uint32_t> remapBase{ remap };
			PlatformInstant start{ PlatformInstant::Now() };
			const HoppeSimplifyResult base{ SimplifyHoppe(meshBase, remapBase, lock, mesh.indices, settings, targetIndexCount) };
			const double baseSeconds{ static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9 };
			const Soup baseSoup{ SoupOf(meshBase, base.indices) };
			std::printf("[a50] %s base: %zu tris | sel %.5f eval %.5f | error %.5g | %.2f s\n", name.c_str(), base.indices.size() / 3, Score(selection, baseSoup),
				Score(evaluation, baseSoup), base.error, baseSeconds);
			hoppe_audit::WriteObj(savedDir / ("a50_" + name + "_" + variant + "_base.obj"), meshBase, base.indices);
			// null の evaluate = 既定と一致の検査。
			{
				RenderMeshData meshNull{ mesh };
				std::vector<uint32_t> remapNull{ remap };
				HoppeRankingHook hookNull{};
				hookNull.candidates = candidates;
				hookNull.startIndexCount = static_cast<size_t>(static_cast<double>(targetIndexCount) * startFactor);
				const HoppeSimplifyResult nullResult{ SimplifyHoppe(meshNull, remapNull, lock, mesh.indices, settings, targetIndexCount, nullptr, &hookNull) };
				std::printf("[a50] %s null-evaluate matches base: %s\n", name.c_str(), nullResult.indices == base.indices ? "yes" : "NO");
			}
			// 画像差の順位。
			RenderMeshData meshRank{ mesh };
			std::vector<uint32_t> remapRank{ remap };
			HookContext ctx{};
			ctx.reference = &selection;
			HoppeRankingHook hook{};
			hook.candidates = candidates;
			hook.startIndexCount = static_cast<size_t>(static_cast<double>(targetIndexCount) * startFactor);
			hook.evaluate = &EvaluatePreview;
			hook.context = &ctx;
			start = PlatformInstant::Now();
			const HoppeSimplifyResult rank{ SimplifyHoppe(meshRank, remapRank, lock, mesh.indices, settings, targetIndexCount, nullptr, &hook) };
			const double rankSeconds{ static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9 };
			const Soup rankSoup{ SoupOf(meshRank, rank.indices) };
			std::printf("[a50] %s rank N %u start x%.2f: %zu tris | sel %.5f eval %.5f | error %.5g | evaluations %llu | %.2f s (%.2f ms / evaluation)\n",
				name.c_str(), candidates, startFactor, rank.indices.size() / 3, Score(selection, rankSoup), Score(evaluation, rankSoup), rank.error,
				ctx.calls, rankSeconds, ctx.calls > 0 ? rankSeconds * 1000.0 / static_cast<double>(ctx.calls) : 0.0);
			hoppe_audit::WriteObj(savedDir / ("a50_" + name + "_" + variant + "_rank.obj"), meshRank, rank.indices);
			std::fflush(stdout);
		}
	}

	// 計測(合否なし。§50.3): Samples/Sandbox/Saved/MeshletHoppeRefitRequest.txt の各行「<guid> <三角形数> <名前> [<変種>]」について、全体 1 回の簡約(既定 H)の
	// 出力の**位置と接続を固定したまま**、法線を元の面から取り直す(§18 の Fit = 範囲平均。溶接の角度は元メッシュから決める)。
	// OBJ: a50_<名前>_<変種>_base.obj(簡約そのまま)/ _fit.obj(取り直し)。比較は scratchpad の a18_cmp.py(別視点の集合は Python の a50_fit.py)。
	TEST(MeshletHoppeRank, DISABLED_RefitNormals)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletHoppeRefitRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletHoppeRefitRequest.txt が無い";
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string guid{}, name{}, variant{ "H" };
			uint64_t targetTriangles{ 0 };
			if (!(fields >> guid >> targetTriangles >> name))
			{
				continue;
			}
			fields >> variant;
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			RenderMeshData mesh{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, mesh));
			std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
			const std::vector<unsigned char> lock{ hoppe_audit::SubmeshBorderLock(mesh, remap) };
			const HoppeSimplifySettings settings{ hoppe_audit::ParseHoppeVariant(variant) };
			const HoppeSimplifyResult base{ SimplifyHoppe(mesh, remap, lock, mesh.indices, settings, static_cast<size_t>(targetTriangles) * 3) };
			hoppe_audit::WriteObj(savedDir / ("a50_" + name + "_" + variant + "_base.obj"), mesh, base.indices);
			// 取り直し: 元の面 = 入力の全三角形(全体 1 回なのでグループ分けなし)。Lock の頂点(サブメッシュ境界)は変えない(簡約と同じ)。
			std::vector<uint32_t> refit{ base.indices };
			WedgeResolveSettings resolve{};
			resolve.fit = true;
			const float weldDegrees{ EstimateWeldDegrees(mesh, mesh.indices, remap) };
			resolve.weldCos = std::cos(Math::DegreesToRadians(weldDegrees));
			const WedgeResolveStats stats{ ResolveWedgeNormals(mesh, remap, lock, mesh.indices, refit, resolve) };
			hoppe_audit::WriteObj(savedDir / ("a50_" + name + "_" + variant + "_fit.obj"), mesh, refit);
			std::printf("[a50fit] %s %s: %zu tris | weld %.1f deg | corners %u unmatched %u appended %u split %u | verts base %zu fit %zu\n", name.c_str(), variant.c_str(),
				refit.size() / 3, weldDegrees, stats.corners, stats.unmatchedCorners, stats.appendedVertices, stats.splitVertices,
				hoppe_audit::UniqueCount(base.indices), hoppe_audit::UniqueCount(refit));
			std::fflush(stdout);
		}
	}

	// §51 A 案(MeshletAttributeResolve::Refit = RefitWedgeNormals)の検査と計測。
	namespace refit_audit
	{
		[[nodiscard]] uint64_t PeakWorkingSetBytes()
		{
			PROCESS_MEMORY_COUNTERS counters{};
			counters.cb = sizeof(counters);
			return K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) ? static_cast<uint64_t>(counters.PeakWorkingSetSize) : 0u;
		}

		// 一意頂点の数: 位置だけ / 位置 + 法線(1°)/ 全属性(位置・法線・UV・接線 = cook が 1 段で出す頂点)。
		struct UniqueCounts final
		{
			size_t positions{ 0 }, positionNormal{ 0 }, fullAttributes{ 0 };
		};
		[[nodiscard]] UniqueCounts CountUnique(const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			std::vector<uint32_t> used{ indices };
			std::sort(used.begin(), used.end());
			used.erase(std::unique(used.begin(), used.end()), used.end());
			std::map<std::array<float, 3>, std::vector<uint32_t>> byPosition{};
			for (const uint32_t v : used)
			{
				const StaticMeshVertex& x{ mesh.vertices[v] };
				byPosition[{ x.position[0], x.position[1], x.position[2] }].push_back(v);
			}
			UniqueCounts out{};
			out.positions = byPosition.size();
			const float cosWeld{ std::cos(Math::DegreesToRadians(1.0f)) };
			for (const auto& [key, members] : byPosition)
			{
				std::vector<std::array<float, 3>> reps{};
				std::set<std::array<float, 11>> full{};
				for (const uint32_t v : members)
				{
					const StaticMeshVertex& x{ mesh.vertices[v] };
					bool found{ false };
					for (const auto& r : reps)
					{
						if (r[0] * x.normal[0] + r[1] * x.normal[1] + r[2] * x.normal[2] >= cosWeld)
						{
							found = true;
							break;
						}
					}
					if (!found)
					{
						reps.push_back({ x.normal[0], x.normal[1], x.normal[2] });
					}
					full.insert({ x.position[0], x.position[1], x.position[2], x.normal[0], x.normal[1], x.normal[2], x.uv[0], x.uv[1], x.tangent[0], x.tangent[1], x.tangent[3] });
				}
				out.positionNormal += reps.size();
				out.fullAttributes += full.size();
			}
			return out;
		}
	}

	// Refit は決定的で、Lock の頂点の角を変えず、参照する頂点の数を入力以下(予算中立)に保ち、選択視点の画像差を悪くしない。
	TEST(MeshletRefit, DeterministicLockedAndBudgetNeutral)
	{
		using namespace hoppe_rank;
		RenderMeshData mesh{ normal_calib::MakePlate(24, 2.0f, 15.0f, true) };
		std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
		std::vector<unsigned char> lock(mesh.vertices.size(), 0);
		for (size_t v = 0; v < mesh.vertices.size(); v += 7)
		{
			lock[v] = 1; // 散らした Lock
		}
		const HoppeSimplifySettings settings{};
		const size_t target{ mesh.indices.size() / 4 / 3 * 3 };
		const HoppeSimplifyResult base{ SimplifyHoppe(mesh, remap, lock, mesh.indices, settings, target) };
		ASSERT_GT(base.indices.size(), 0u);
		lock.resize(mesh.vertices.size(), 0);
		MeshletRefitSettings refit{};
		refit.resolution = 128;
		refit.iterations = 200;
		RenderMeshData meshA{ mesh }, meshB{ mesh };
		std::vector<uint32_t> remapA{ remap }, remapB{ remap };
		std::vector<uint32_t> outA{ base.indices }, outB{ base.indices };
		const RefitStats statsA{ RefitWedgeNormals(meshA, remapA, lock, mesh.indices, outA, refit) };
		const RefitStats statsB{ RefitWedgeNormals(meshB, remapB, lock, mesh.indices, outB, refit) };
		EXPECT_GT(statsA.observations, 0u);
		EXPECT_EQ(outA, outB); // 決定的
		EXPECT_EQ(meshA.vertices.size(), meshB.vertices.size());
		for (size_t v = 0; v < meshA.vertices.size(); ++v)
		{
			EXPECT_EQ(0, std::memcmp(&meshA.vertices[v], &meshB.vertices[v], sizeof(StaticMeshVertex))) << v;
		}
		EXPECT_EQ(remapA.size(), meshA.vertices.size());
		// Lock の頂点の角は index も法線も不変。元の頂点は書き換えない(足すだけ)。
		for (size_t c = 0; c < base.indices.size(); ++c)
		{
			if (base.indices[c] < lock.size() && lock[base.indices[c]] != 0)
			{
				EXPECT_EQ(base.indices[c], outA[c]) << c;
			}
		}
		for (size_t v = 0; v < mesh.vertices.size(); ++v)
		{
			EXPECT_EQ(0, std::memcmp(&mesh.vertices[v], &meshA.vertices[v], sizeof(StaticMeshVertex))) << v;
		}
		// 予算中立: 参照する頂点の数は入力以下。
		EXPECT_LE(hoppe_audit::UniqueCount(outA), hoppe_audit::UniqueCount(base.indices));
		EXPECT_LE(statsA.groups, statsA.budget);
		// 選択視点(14 方向)の画像差は悪化しない(当てはめは別の 20 方向)。
		const Soup original{ SoupOf(mesh, mesh.indices) };
		const Reference reference{ MakeReference(original, SelectionViews(), 128) };
		const double before{ Score(reference, SoupOf(mesh, base.indices)) };
		const double after{ Score(reference, SoupOf(meshA, outA)) };
		EXPECT_LE(after, before + 1.0e-4) << before << " -> " << after;
	}

	// 計測(合否なし。§51 段 1): Samples/Sandbox/Saved/MeshletRefitRequest.txt の各行「<guid> <三角形数> <名前> <予算係数> [<変種>]」について、全体 1 回の簡約(既定 H)の
	// 出力に Refit(方向 20・格子 256・500 歩)を掛け、観測・組・時間・メモリ・一意頂点(位置 / 位置 + 法線 / 全属性)を印字し、OBJ(a51_<名前>_f<係数>_{src,base,refit}.obj)を書く。
	TEST(MeshletRefit, DISABLED_Stage1)
	{
		using namespace refit_audit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		if (cookedDir.empty())
		{
			GTEST_SKIP() << "Cooked ディレクトリなし";
		}
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletRefitRequest.txt" };
		if (!request)
		{
			GTEST_SKIP() << "MeshletRefitRequest.txt が無い";
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string guid{}, name{}, variant{ "H" };
			uint64_t targetTriangles{ 0 };
			float budgetFactor{ 1.0f };
			if (!(fields >> guid >> targetTriangles >> name >> budgetFactor))
			{
				continue;
			}
			uint32_t resolution{ 256 }, iterations{ 500 };
			std::string flags{};
			fields >> variant >> resolution >> iterations >> flags; // 任意: 変種(既定 H)・格子(既定 256)・歩数(既定 500)・旗(S = 共有ラスタ、L = 線形最小二乗)
			if (variant.empty())
			{
				variant = "H";
			}
			const auto source{ sources.find(guid) };
			ASSERT_NE(source, sources.end()) << guid;
			RenderMeshData mesh{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, mesh));
			std::vector<uint32_t> remap{ hoppe_audit::PositionRemapOf(mesh) };
			std::vector<unsigned char> lock{ hoppe_audit::SubmeshBorderLock(mesh, remap) };
			const HoppeSimplifySettings settings{ hoppe_audit::ParseHoppeVariant(variant) };
			const HoppeSimplifyResult base{ SimplifyHoppe(mesh, remap, lock, mesh.indices, settings, static_cast<size_t>(targetTriangles) * 3) };
			lock.resize(mesh.vertices.size(), 0);
			const std::string tag{ name + "_f" + std::to_string(budgetFactor).substr(0, 4) + "_r" + std::to_string(resolution) + "_i" + std::to_string(iterations)
				+ (flags.empty() || flags == "-" ? std::string{} : "_" + flags) };
			hoppe_audit::WriteObj(savedDir / ("a51_" + tag + "_src.obj"), mesh, mesh.indices);
			hoppe_audit::WriteObj(savedDir / ("a51_" + tag + "_base.obj"), mesh, base.indices);
			const UniqueCounts ub{ CountUnique(mesh, base.indices) };
			MeshletRefitSettings refit{};
			refit.budgetFactor = budgetFactor;
			refit.resolution = resolution;
			refit.iterations = iterations;
			refit.linearSolve = flags.find('L') != std::string::npos;
			refit.sharedSourceRaster = flags.find('S') != std::string::npos;
			if (const size_t s{ flags.find('S') }; s != std::string::npos && s + 1 < flags.size() && std::isdigit(static_cast<unsigned char>(flags[s + 1])) != 0)
			{
				refit.depthTolerancePixels = std::stof(flags.substr(s + 1)); // S<画素> = 共有ラスタの対応の深度の許容差(既定 2)
			}
			std::vector<uint32_t> out{ base.indices };
			const uint64_t peakBefore{ PeakWorkingSetBytes() };
			const size_t verticesBefore{ mesh.vertices.size() };
			const PlatformInstant start{ PlatformInstant::Now() };
			RefitSourceRaster shared{};
			if (refit.sharedSourceRaster)
			{
				BuildRefitSourceRaster(mesh, mesh.indices, refit, shared); // 時間に含める(資産ごとに 1 回の分)
			}
			const RefitStats stats{ RefitWedgeNormals(mesh, remap, lock, mesh.indices, out, refit, nullptr, refit.sharedSourceRaster ? &shared : nullptr, 0.0f) };
			const double seconds{ static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9 };
			const uint64_t peakAfter{ PeakWorkingSetBytes() };
			const UniqueCounts ur{ CountUnique(mesh, out) };
			hoppe_audit::WriteObj(savedDir / ("a51_" + tag + "_refit.obj"), mesh, out);
			std::printf("[a51] %s %s target %llu factor %.2f res %u iters %u | base tris %zu unique pos %zu pos+normal %zu full %zu (bytes %zu) | "
						"refit unique pos %zu pos+normal %zu full %zu (bytes %zu) appended %u (vertices %zu -> %zu) | obs %llu dropped %.2f%% (%.1f MB) corners %u budget %u groups %u merges %u reverted %u | "
						"seconds total %.2f (obs %.2f fit %.2f merge %.2f refit %.2f) | peak working set %.1f -> %.1f MB\n",
				name.c_str(), variant.c_str(), targetTriangles, budgetFactor, resolution, iterations, base.indices.size() / 3, ub.positions, ub.positionNormal, ub.fullAttributes, ub.fullAttributes * sizeof(StaticMeshVertex),
				ur.positions, ur.positionNormal, ur.fullAttributes, ur.fullAttributes * sizeof(StaticMeshVertex), stats.appendedVertices, verticesBefore, mesh.vertices.size(),
				stats.observations, stats.observations > 0 ? 100.0 * static_cast<double>(stats.droppedWrongSide) / static_cast<double>(stats.observations) : 0.0,
				static_cast<double>(stats.observationBytes) / 1048576.0, stats.corners, stats.budget, stats.groups, stats.merges, stats.revertedGroups,
				seconds, stats.secondsObservations, stats.secondsFit, stats.secondsMerge, stats.secondsRefit,
				static_cast<double>(peakBefore) / 1048576.0, static_cast<double>(peakAfter) / 1048576.0);
			std::fflush(stdout);
		}
	}
}
