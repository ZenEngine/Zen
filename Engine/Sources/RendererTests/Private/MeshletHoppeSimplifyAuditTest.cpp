#include "TestPaths.h" // FindSandboxCookedDir(exe 相対)
#include <ZnMeshCook/HoppeSimplify.h>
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
				case 'q': settings.quadricUpdate = value >= 2.0f ? HoppeQuadricUpdate::Memoryless : (value >= 1.0f ? HoppeQuadricUpdate::Carry : HoppeQuadricUpdate::Rebuild); break;
				default: break;
				}
			}
			return settings;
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
				{
					std::istringstream modifiers{ fullVariant };
					std::string modifier{};
					std::getline(modifiers, variant, '+');
					while (std::getline(modifiers, modifier, '+'))
					{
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
				}
			}
		}
	}
}
