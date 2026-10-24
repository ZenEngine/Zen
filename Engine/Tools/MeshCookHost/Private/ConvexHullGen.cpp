// CoACD による凸包生成(エディタの明示操作「Generate Collision」から P/Invoke される)。
// cook 経路(ZenCookStaticMesh)からは呼ばない — 生成結果は C# が StaticMeshAsset(ソース)へ
// 保存し、cook はそれを product へ詰め替えるだけ(UE の BodySetup と同じ責務分割)。
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <cstdint>
#include <utility>
#include <exception>

ZEN_THIRD_PARTY_INCLUDES_START
#include <coacd.h>
#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <array>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace
{
	/** Jolt のプロセス初期化(SingleHull の ConvexHullShape 構築に必要。1 回だけ)。 */
	void EnsureJoltInitialized()
	{
		static const bool initialized{ []
		{
			JPH::RegisterDefaultAllocator();
			JPH::Factory::sInstance = new JPH::Factory();
			JPH::RegisterTypes();
			return true;
		}() };
		(void)initialized;
	}

	struct PositionKey final
	{
		float x, y, z;
		bool operator==(const PositionKey&) const = default;
	};

	struct PositionKeyHash final
	{
		size_t operator()(const PositionKey& key) const noexcept
		{
			// FNV-1a(12B)。厳密一致で足りる(UV シーム複製は同一ビットの位置を持つ)。
			uint32_t hash{ 2166136261u };
			const auto mix{ [&hash](float v)
			{
				uint32_t bits;
				std::memcpy(&bits, &v, sizeof(bits));
				hash = (hash ^ bits) * 16777619u;
			} };
			mix(key.x);
			mix(key.y);
			mix(key.z);
			return hash;
		}
	};

	/**
	* 位置ウェルド: UV シーム/法線分割で複製された頂点を厳密一致で束ね、縮退三角形を除いた
	* (positions, triangles) を作る。CoACD(openvdb 前処理なしビルド)は 2-manifold を要求するため、
	* 少なくとも複製由来の非多様体化はここで解消してから渡す。
	*/
	void WeldPositions(const zen::RenderMeshData& mesh,
		std::vector<std::array<double, 3>>& outPositions, std::vector<std::array<int, 3>>& outTriangles)
	{
		std::unordered_map<PositionKey, int, PositionKeyHash> unique;
		unique.reserve(mesh.vertices.size());
		std::vector<int> remap;
		remap.reserve(mesh.vertices.size());
		for (const zen::StaticMeshVertex& vertex : mesh.vertices)
		{
			const PositionKey key{ vertex.position[0], vertex.position[1], vertex.position[2] };
			const auto [it, inserted]{ unique.try_emplace(key, static_cast<int>(outPositions.size())) };
			if (inserted)
			{
				outPositions.push_back({ static_cast<double>(key.x), static_cast<double>(key.y),
					static_cast<double>(key.z) });
			}
			remap.push_back(it->second);
		}
		outTriangles.reserve(mesh.indices.size() / 3);
		for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			const int a{ remap[mesh.indices[i]] };
			const int b{ remap[mesh.indices[i + 1]] };
			const int c{ remap[mesh.indices[i + 2]] };
			if (a == b || b == c || a == c)
			{
				continue; // 縮退(ウェルドで潰れた)三角形は落とす
			}
			outTriangles.push_back({ a, b, c });
		}
	}
}

extern "C"
{
	/** 凸包群(全ハル連結の float3 点列 + ハルごとの点数/三角形)。本 DLL が確保し ZenFreeConvexHulls で解放。 */
	struct ZenConvexHullSet
	{
		float* points;             // float3 × pointCount(ハル順に連結)
		uint32_t pointCount;
		uint32_t* hullPointCounts; // ハル i の点数(サイズ hullCount)
		uint32_t hullCount;
		uint32_t* indices;         // 三角形リスト(ハル順連結。値は**ハルローカル** 0..pointCount-1)。可視化用
		uint32_t indexCount;
		uint32_t* hullIndexCounts; // ハル i のインデックス数(サイズ hullCount)
	};

	/**
	* SingleHull(即席モード): 全頂点の凸包 1 個を Jolt のハルビルダーで作る(ミリ秒・CoACD 非経由)。
	* ランタイムの ConvexHullShape と同じビルダーなので形状が物理と厳密に一致する。
	* 平板等の体積ゼロ形状は失敗(false)= 呼び出し側が分解モードを案内する。
	*/
	[[nodiscard]] bool BuildSingleHull(const std::vector<std::array<double, 3>>& positions,
		std::vector<coacd::Mesh>& outHulls)
	{
		EnsureJoltInitialized();
		JPH::Array<JPH::Vec3> points;
		points.reserve(positions.size());
		for (const std::array<double, 3>& p : positions)
		{
			points.push_back(JPH::Vec3{ static_cast<float>(p[0]), static_cast<float>(p[1]),
				static_cast<float>(p[2]) });
		}
		JPH::ConvexHullShapeSettings settings{ points };
		const JPH::ShapeSettings::ShapeResult result{ settings.Create() };
		if (result.HasError())
		{
			return false;
		}
		const auto* shape{ static_cast<const JPH::ConvexHullShape*>(result.Get().GetPtr()) };

		// GetPoint は**重心相対**の座標を返す(ConvexHullShape はローカル原点=重心)。保存する点は
		// メッシュローカル空間の契約なので重心を足し戻す(足し忘れると形は合うが位置がズレる)。
		const JPH::Vec3 centerOfMass{ shape->GetCenterOfMass() };
		coacd::Mesh hull{};
		hull.vertices.reserve(shape->GetNumPoints());
		for (JPH::uint i = 0; i < shape->GetNumPoints(); ++i)
		{
			const JPH::Vec3 p{ shape->GetPoint(i) + centerOfMass };
			hull.vertices.push_back({ p.GetX(), p.GetY(), p.GetZ() });
		}
		// 面(凸多角形)を fan 三角形化して可視化用三角形にする。
		JPH::uint faceVertices[256];
		for (JPH::uint face = 0; face < shape->GetNumFaces(); ++face)
		{
			const JPH::uint count{ shape->GetFaceVertices(face, 256, faceVertices) };
			for (JPH::uint k = 1; k + 1 < count; ++k)
			{
				hull.indices.push_back({ static_cast<int>(faceVertices[0]),
					static_cast<int>(faceVertices[k]), static_cast<int>(faceVertices[k + 1]) });
			}
		}
		if (hull.vertices.size() < 4 || hull.indices.empty())
		{
			return false;
		}
		outHulls.push_back(std::move(hull));
		return true;
	}

	/**
	* StaticMesh source(.znasset: bulk[0]=ImportedMeshGeometry)から凸包群を生成する。
	* mode: 0 = SingleHull(即席・全頂点の単一凸包。大多数の小物向け既定)
	*       1 = CoACD 分解(凹型向け高品質。threshold/maxHulls/maxHullVertices が効く)
	* threshold = 分解の許容凹み(CoACD 既定 0.05。小さいほどハルが増え忠実)。
	* maxHulls <= 0 = 無制限。maxHullVertices = ハルあたり頂点上限(Jolt 上限 256)。
	* 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=空メッシュ / 5=生成失敗
	* (SingleHull: 体積ゼロ形状等 / CoACD: 分解不能。ログ相当は C# 側)。
	*/
	__declspec(dllexport) int ZenGenerateConvexHulls(const char* inputPath, int mode,
		double threshold, int maxHulls, int maxHullVertices, uint32_t seed, ZenConvexHullSet* outSet)
	{
		if (inputPath == nullptr || outSet == nullptr || threshold <= 0.0 || maxHullVertices < 4)
		{
			return 1;
		}
		*outSet = ZenConvexHullSet{};

		zen::RenderMeshData mesh{};
		if (!zen::ReadImportedMeshGeometryFromAsset(reinterpret_cast<const char8_t*>(inputPath), mesh))
		{
			return 2;
		}
		if (mesh.vertices.empty() || mesh.indices.empty())
		{
			return 3;
		}

		coacd::Mesh input{};
		WeldPositions(mesh, input.vertices, input.indices);
		if (input.indices.empty())
		{
			return 3;
		}

		std::vector<coacd::Mesh> hulls;
		if (mode == 0)
		{
			if (!BuildSingleHull(input.vertices, hulls))
			{
				return 5;
			}
		}
		else
		{
			try
			{
				coacd::set_log_level("error");
				// preprocess "auto": 多様体ならそのまま、非多様体は openvdb ボクセル化で水密再構築してから
				// 分解(ゲームメッシュは開いた境界/めり込みが普通=前処理が本流)。ウェルドは manifold 判定を
				// 通しやすくする前段(UV シーム複製の解消)として引き続き有効。
				hulls = coacd::CoACD(input, threshold,
					/*max_convex_hull*/ maxHulls <= 0 ? -1 : maxHulls,
					/*preprocess*/ "auto",
					/*prep_resolution*/ 50, /*sample_resolution*/ 2000,
					/*mcts_nodes*/ 20, /*mcts_iteration*/ 150, /*mcts_max_depth*/ 3,
					/*pca*/ false, /*merge*/ true, /*decimate*/ maxHullVertices < 256,
					/*max_ch_vertex*/ maxHullVertices,
					/*extrude*/ false, /*extrude_margin*/ 0.01,
					/*apx_mode*/ "ch", seed, /*real_metric*/ false);
			}
			catch (const std::exception&)
			{
				return 5; // 前処理でも救えない入力(まれ)
			}
		}
		if (hulls.empty())
		{
			return 5;
		}

		uint32_t totalPoints{ 0 };
		uint32_t totalIndices{ 0 };
		for (const coacd::Mesh& hull : hulls)
		{
			totalPoints += static_cast<uint32_t>(hull.vertices.size());
			totalIndices += static_cast<uint32_t>(hull.indices.size()) * 3;
		}

		auto* points{ new float[static_cast<size_t>(totalPoints) * 3] };
		auto* counts{ new uint32_t[hulls.size()] };
		auto* indices{ new uint32_t[totalIndices] };
		auto* indexCounts{ new uint32_t[hulls.size()] };
		size_t writePoint{ 0 };
		size_t writeIndex{ 0 };
		for (size_t h = 0; h < hulls.size(); ++h)
		{
			counts[h] = static_cast<uint32_t>(hulls[h].vertices.size());
			for (const std::array<double, 3>& p : hulls[h].vertices)
			{
				points[writePoint++] = static_cast<float>(p[0]);
				points[writePoint++] = static_cast<float>(p[1]);
				points[writePoint++] = static_cast<float>(p[2]);
			}
			indexCounts[h] = static_cast<uint32_t>(hulls[h].indices.size()) * 3;
			for (const std::array<int, 3>& triangle : hulls[h].indices)
			{
				indices[writeIndex++] = static_cast<uint32_t>(triangle[0]); // ハルローカル index
				indices[writeIndex++] = static_cast<uint32_t>(triangle[1]);
				indices[writeIndex++] = static_cast<uint32_t>(triangle[2]);
			}
		}
		outSet->points = points;
		outSet->pointCount = totalPoints;
		outSet->hullPointCounts = counts;
		outSet->hullCount = static_cast<uint32_t>(hulls.size());
		outSet->indices = indices;
		outSet->indexCount = totalIndices;
		outSet->hullIndexCounts = indexCounts;
		return 0;
	}

	__declspec(dllexport) void ZenFreeConvexHulls(ZenConvexHullSet* set)
	{
		if (set == nullptr)
		{
			return;
		}
		delete[] set->points;
		delete[] set->hullPointCounts;
		delete[] set->indices;
		delete[] set->hullIndexCounts;
		*set = ZenConvexHullSet{};
	}
}
