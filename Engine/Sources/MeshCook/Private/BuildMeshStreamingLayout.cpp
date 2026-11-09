#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/MeshVertexPack.h>
#include <algorithm>
#include <cstring>
#include <numeric>
#include <string>
#include <unordered_map>
#include <utility>

// ページ化(Docs/Design/MeshStreaming.md §4)。
//   1. 分割グループを「段の降順 → 同じ段は中心のモートン順」に並べる(依存は必ず前を指す = 循環しない)
//   2. 先頭から根の予算に収まるまで根に入れる(根クラスタは常に根)= 根は上向きに閉じる
//   3. 残りを 64 KB 以下のページへ貪欲に詰める(グループは分けない)
//   4. 根ブロック(頂点ヘッダ・クラスタヘッダ・LOD 表・カリング情報・ストリーミングヘッダ・根のクラスタデータ)と
//      ページ本体を GPU の形で書く
namespace zen
{
	namespace
	{
		[[nodiscard]] constexpr uint32_t Align16(const uint32_t value) noexcept
		{
			return (value + 15u) & ~15u;
		}

		// 10 bit の値を 3 軸モートン用に広げる。
		[[nodiscard]] uint32_t SpreadBits10(uint32_t value) noexcept
		{
			value &= 0x3FFu;
			value = (value | (value << 16)) & 0x030000FFu;
			value = (value | (value << 8)) & 0x0300F00Fu;
			value = (value | (value << 4)) & 0x030C30C3u;
			value = (value | (value << 2)) & 0x09249249u;
			return value;
		}

		[[nodiscard]] uint32_t MortonOf(const float center[3], const RenderMeshData& mesh) noexcept
		{
			const float lo[3]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ() };
			const float hi[3]{ mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
			uint32_t code{ 0 };
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				const float extent{ hi[axis] - lo[axis] };
				const float t{ extent > 0.0f ? std::clamp((center[axis] - lo[axis]) / extent, 0.0f, 1.0f) : 0.0f };
				code |= SpreadBits10(static_cast<uint32_t>(t * 1023.0f)) << axis;
			}
			return code;
		}

		/**
		* クラスタ集合 1 つ分の区画(根のクラスタデータ / ページ 1 つ)。並び = [頂点参照 u32 × V][三角形 u32 × T][16 B 境界][頂点 16 B × M]。
		* 頂点は区画の中で重複を除く(区画をまたいで共有しない)。
		*/
		struct ClusterSection final
		{
			std::vector<uint32_t> clusters{};      // 元のクラスタ番号(区画内の並び順)
			std::vector<uint32_t> vertexRefs{};    // 区画内の頂点番号
			std::vector<uint32_t> triangles{};     // i0 | i1<<8 | i2<<16(クラスタ内の頂点番号。元のまま)
			std::vector<uint32_t> vertices{};      // 元の頂点番号(区画内の頂点番号の順)
			std::vector<uint32_t> refStart{};      // clusters と並列: 頂点参照の開始
			std::vector<uint32_t> triangleStart{}; // clusters と並列: 三角形の開始
			std::unordered_map<uint32_t, uint32_t> localOf{};

			void Add(const RenderMeshData& mesh, const uint32_t cluster)
			{
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[cluster] };
				const uint32_t vertexCount{ meshlet.counts & 0xFFu };
				const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
				clusters.push_back(cluster);
				refStart.push_back(static_cast<uint32_t>(vertexRefs.size()));
				triangleStart.push_back(static_cast<uint32_t>(triangles.size()));
				for (uint32_t v = 0; v < vertexCount; ++v)
				{
					const uint32_t global{ mesh.meshletVertices[meshlet.vertexOffset + v] };
					const auto [it, inserted]{ localOf.emplace(global, static_cast<uint32_t>(vertices.size())) };
					if (inserted)
					{
						vertices.push_back(global);
					}
					vertexRefs.push_back(it->second);
				}
				// 多材質クラスタは三角形語の直後の範囲表も一緒に運ぶ(MeshletMultiMaterialClusters.md F3。page.triangleCount = 三角形と表の語数)。
				const uint32_t words{ triangleCount + MeshletMaterialTableWords(meshlet) };
				for (uint32_t t = 0; t < words; ++t)
				{
					triangles.push_back(mesh.meshletTriangles[meshlet.triangleOffset + t]);
				}
			}

			[[nodiscard]] uint32_t VertexDataOffset() const noexcept
			{
				return Align16(static_cast<uint32_t>((vertexRefs.size() + triangles.size()) * sizeof(uint32_t)));
			}

			[[nodiscard]] uint64_t ByteSize() const noexcept
			{
				return static_cast<uint64_t>(VertexDataOffset()) + vertices.size() * kPackedMeshVertexStride;
			}
		};

		/** 区画を GPU の形で書く(頂点参照 = vertexRefBase + 区画内の頂点番号)。out は ByteSize() 以上あること。 */
		void WriteSection(const RenderMeshData& mesh, const ClusterSection& section, const MeshVertexQuantization& quant,
			const uint32_t vertexRefBase, std::byte* out)
		{
			uint32_t* const words{ reinterpret_cast<uint32_t*>(out) };
			for (size_t i = 0; i < section.vertexRefs.size(); ++i)
			{
				words[i] = vertexRefBase + section.vertexRefs[i];
			}
			std::memcpy(words + section.vertexRefs.size(), section.triangles.data(), section.triangles.size() * sizeof(uint32_t));
			std::byte* const vertexOut{ out + section.VertexDataOffset() };
			for (size_t i = 0; i < section.vertices.size(); ++i)
			{
				PackMeshVertex(mesh.vertices[section.vertices[i]], quant, vertexOut + i * kPackedMeshVertexStride);
			}
		}

		void SetError(std::string* outError, std::string message)
		{
			if (outError != nullptr)
			{
				*outError = std::move(message);
			}
		}

		void WriteU32AsFloatBits(float& dst, const uint32_t value) noexcept
		{
			std::memcpy(&dst, &value, sizeof(value));
		}
	}

	bool BuildMeshStreamingLayout(const RenderMeshData& mesh, const MeshStreamingBuildOptions& options,
		MeshStreamingLayout& outLayout, std::string* outError)
	{
		outLayout = MeshStreamingLayout{};
		const uint32_t clusterCount{ static_cast<uint32_t>(mesh.meshlets.size()) };
		// §4.1: ページ化しない条件(DAG 無し・植生ストリームあり・追加の頂点属性あり・描画データ無し)。
		// 追加の頂点属性(頂点カラー / UV1)はページの頂点が 16B パックだけなので運べない(VertexColorUv1.md §4)。
		if (clusterCount == 0 || mesh.meshletCullInfo.size() != clusterCount || mesh.dagGroups.empty()
			|| !mesh.foliageVertices.empty() || !mesh.vertexAttributes.empty() || mesh.vertices.empty())
		{
			return true;
		}
		if (mesh.meshletGroup.size() != clusterCount || mesh.meshletChildGroup.size() != clusterCount)
		{
			SetError(outError, "DAG のグループ構造(meshletGroup / meshletChildGroup)がクラスタ数と合わない");
			return false;
		}
		const uint32_t groupCount{ static_cast<uint32_t>(mesh.dagGroups.size()) };

		// 1. 並び: 段の降順 → モートン順 → 番号(決定的)。
		std::vector<uint32_t> order(groupCount);
		std::iota(order.begin(), order.end(), 0u);
		std::vector<uint32_t> morton(groupCount);
		for (uint32_t g = 0; g < groupCount; ++g)
		{
			morton[g] = MortonOf(mesh.dagGroups[g].center, mesh);
		}
		std::sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b)
		{
			const MeshletDagGroup& ga{ mesh.dagGroups[a] };
			const MeshletDagGroup& gb{ mesh.dagGroups[b] };
			if (ga.level != gb.level)
			{
				return ga.level > gb.level;
			}
			if (morton[a] != morton[b])
			{
				return morton[a] < morton[b];
			}
			return a < b;
		});

		// 2. 根: 根クラスタ(どのグループにも居ない)+ 並びの先頭から予算に収まるグループ。
		ClusterSection root{};
		for (uint32_t c = 0; c < clusterCount; ++c)
		{
			if (mesh.meshletGroup[c] == kNoMeshletDagGroup)
			{
				root.Add(mesh, c);
			}
		}
		std::vector<uint32_t> pageOfGroup(groupCount, kMeshStreamingNoPage);
		std::vector<uint8_t> groupInRoot(groupCount, 0);
		size_t firstPagedGroup{ 0 };
		for (; firstPagedGroup < order.size(); ++firstPagedGroup)
		{
			ClusterSection tentative{ root };
			for (const uint32_t member : mesh.dagGroups[order[firstPagedGroup]].members)
			{
				tentative.Add(mesh, member);
			}
			if (tentative.ByteSize() > options.rootBudgetBytes)
			{
				break; // 先頭からの連続した範囲だけを根にする(上向きに閉じる)
			}
			root = std::move(tentative);
			groupInRoot[order[firstPagedGroup]] = 1;
		}
		if (firstPagedGroup == order.size())
		{
			return true; // 全部が根に収まる = ページ化しない(§4.1)
		}

		// 根が上向きに閉じているか(並びの性質から成り立つはず。崩れたら前提違反として止める)。
		for (uint32_t g = 0; g < groupCount; ++g)
		{
			if (groupInRoot[g] == 0)
			{
				continue;
			}
			for (const uint32_t generated : mesh.dagGroups[g].generated)
			{
				const uint32_t parentGroup{ mesh.meshletGroup[generated] };
				if (parentGroup != kNoMeshletDagGroup && groupInRoot[parentGroup] == 0)
				{
					SetError(outError, "根が上向きに閉じていない(粗い側のグループが根に無い)");
					return false;
				}
			}
		}

		// 3. ページ: 残りを 64 KB 以下へ貪欲に詰める(グループは分けない)。
		std::vector<ClusterSection> pageSections;
		std::vector<std::vector<uint32_t>> pageGroups;
		for (size_t i = firstPagedGroup; i < order.size(); ++i)
		{
			const uint32_t g{ order[i] };
			ClusterSection alone{};
			for (const uint32_t member : mesh.dagGroups[g].members)
			{
				alone.Add(mesh, member);
			}
			if (alone.ByteSize() > kMeshStreamingPageBytes)
			{
				SetError(outError, "分割グループ 1 つがページ(64 KB)に収まらない");
				return false;
			}
			if (!pageSections.empty())
			{
				ClusterSection tentative{ pageSections.back() };
				for (const uint32_t member : mesh.dagGroups[g].members)
				{
					tentative.Add(mesh, member);
				}
				if (tentative.ByteSize() <= kMeshStreamingPageBytes)
				{
					pageSections.back() = std::move(tentative);
					pageGroups.back().push_back(g);
					pageOfGroup[g] = static_cast<uint32_t>(pageSections.size() - 1);
					continue;
				}
			}
			pageSections.push_back(std::move(alone));
			pageGroups.push_back({ g });
			pageOfGroup[g] = static_cast<uint32_t>(pageSections.size() - 1);
		}
		const uint32_t pageCount{ static_cast<uint32_t>(pageSections.size()) };

		// 新しいクラスタ番号: 根のクラスタ → ページ 0 → ページ 1 …(同じページのクラスタは連続)。
		std::vector<uint32_t> newIndexOf(clusterCount, 0xFFFFFFFFu);
		std::vector<uint32_t> oldIndexOf;
		oldIndexOf.reserve(clusterCount);
		for (const uint32_t c : root.clusters)
		{
			newIndexOf[c] = static_cast<uint32_t>(oldIndexOf.size());
			oldIndexOf.push_back(c);
		}
		const uint32_t rootClusterCount{ static_cast<uint32_t>(oldIndexOf.size()) };
		std::vector<uint32_t> pageFirstCluster(pageCount);
		for (uint32_t p = 0; p < pageCount; ++p)
		{
			pageFirstCluster[p] = static_cast<uint32_t>(oldIndexOf.size());
			for (const uint32_t c : pageSections[p].clusters)
			{
				newIndexOf[c] = static_cast<uint32_t>(oldIndexOf.size());
				oldIndexOf.push_back(c);
			}
		}
		if (oldIndexOf.size() != clusterCount)
		{
			SetError(outError, "クラスタの割り当てが重複・欠落している(分割グループの members がクラスタを 1 回ずつ覆っていない)");
			return false;
		}

		// 依存: ページ P のグループ G について、G の generated が属するグループのページ(自分と根は除く)。必ず前のページ。
		MeshStreamingLayout layout{};
		layout.paged = true;
		layout.clusterCount = clusterCount;
		layout.rootClusterCount = rootClusterCount;
		layout.sourceClusterOf = oldIndexOf;
		layout.pages.resize(pageCount);
		for (uint32_t p = 0; p < pageCount; ++p)
		{
			std::vector<uint32_t> deps;
			for (const uint32_t g : pageGroups[p])
			{
				for (const uint32_t generated : mesh.dagGroups[g].generated)
				{
					const uint32_t parentGroup{ mesh.meshletGroup[generated] };
					if (parentGroup == kNoMeshletDagGroup)
					{
						continue; // 根クラスタ(根ブロックにある)
					}
					const uint32_t depPage{ pageOfGroup[parentGroup] };
					if (depPage == kMeshStreamingNoPage || depPage == p)
					{
						continue;
					}
					if (depPage > p)
					{
						SetError(outError, "ページの依存が後ろのページを指す(並びの前提違反)");
						return false;
					}
					deps.push_back(depPage);
				}
			}
			std::sort(deps.begin(), deps.end());
			deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
			layout.pages[p].firstDependency = static_cast<uint32_t>(layout.dependencies.size());
			layout.pages[p].dependencyCount = static_cast<uint32_t>(deps.size());
			layout.dependencies.insert(layout.dependencies.end(), deps.begin(), deps.end());
		}

		// 4. 根ブロックの並び(§4.5)。
		MeshStreamingRootLayout& rl{ layout.root };
		rl.meshletViewOffset = kPackedMeshVertexHeaderBytes;
		rl.lodsOffset = rl.meshletViewOffset + clusterCount * static_cast<uint32_t>(sizeof(StaticMeshMeshlet));
		rl.cullInfoOffset = Align16(rl.lodsOffset + static_cast<uint32_t>(sizeof(StaticMeshMeshletLod)));
		rl.streamHeaderOffset = rl.cullInfoOffset + clusterCount * static_cast<uint32_t>(sizeof(MeshletCullInfo));
		// クラスタの遮蔽の箱(RenderPipeline.md §2-1-h): ストリーミングヘッダの直後(16 B 境界まで)。ヘッダの flags bit1 で有無を示す。
		// 根の予算はクラスタデータだけを数える(上で決め済み)ので、箱の有無でページ分けは変わらない。
		const bool clusterBoxes{ mesh.meshletBoxes.size() == mesh.meshlets.size() };
		rl.clusterDataOffset = rl.streamHeaderOffset + 16u
			+ (clusterBoxes ? static_cast<uint32_t>(MeshletOcclusionBoxSectionBytes(clusterCount)) : 0u);
		rl.vertexDataOffset = rl.clusterDataOffset + root.VertexDataOffset();
		rl.vertexCount = static_cast<uint32_t>(root.vertices.size());
		const uint64_t rootBytes{ static_cast<uint64_t>(rl.clusterDataOffset) + root.ByteSize() };
		if (rootBytes > 0x7FFFFFFFull)
		{
			SetError(outError, "根ブロックが大きすぎる");
			return false;
		}
		layout.rootBlock.assign(static_cast<size_t>(rootBytes), std::byte{ 0 });
		std::byte* const block{ layout.rootBlock.data() };

		const float quantMin[3]{ mesh.boundsMin.GetX(), mesh.boundsMin.GetY(), mesh.boundsMin.GetZ() };
		const float quantMax[3]{ mesh.boundsMax.GetX(), mesh.boundsMax.GetY(), mesh.boundsMax.GetZ() };
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(quantMin, quantMax) };
		WriteMeshVertexHeader(block, quant);
		layout.positionBias[0] = quant.bias[0];
		layout.positionBias[1] = quant.bias[1];
		layout.positionBias[2] = quant.bias[2];
		layout.positionStep = quant.step;

		// 頂点参照の値 = 頂点 SRV(根ブロックの先頭)から数えた頂点番号 = (byte 位置 - 頂点ヘッダ) / 16。
		const uint32_t rootVertexBase{ (rl.vertexDataOffset - kPackedMeshVertexHeaderBytes) / kPackedMeshVertexStride };
		// クラスタヘッダの offset = メッシュレット SRV(根ブロック +32)から数えた 4 B 単位の位置。
		const uint32_t rootElementBase{ (rl.clusterDataOffset - rl.meshletViewOffset) / 4u };
		WriteSection(mesh, root, quant, rootVertexBase, block + rl.clusterDataOffset);

		// クラスタヘッダとカリング情報(新しい番号の順)。
		auto* const headers{ reinterpret_cast<StaticMeshMeshlet*>(block + rl.meshletViewOffset) };
		auto* const cullInfos{ reinterpret_cast<MeshletCullInfo*>(block + rl.cullInfoOffset) };
		auto writeCluster = [&](const ClusterSection& section, const size_t indexInSection, const uint32_t elementBase)
		{
			const uint32_t oldIndex{ section.clusters[indexInSection] };
			const uint32_t newIndex{ newIndexOf[oldIndex] };
			StaticMeshMeshlet header{ mesh.meshlets[oldIndex] };
			const uint32_t vertexRefCount{ static_cast<uint32_t>(section.vertexRefs.size()) };
			header.vertexOffset = elementBase + section.refStart[indexInSection];
			header.triangleOffset = elementBase + vertexRefCount + section.triangleStart[indexInSection];
			std::memcpy(&headers[newIndex], &header, sizeof(header));

			MeshletCullInfo info{ mesh.meshletCullInfo[oldIndex] };
			const uint32_t group{ mesh.meshletGroup[oldIndex] };
			const uint32_t child{ mesh.meshletChildGroup[oldIndex] };
			WriteU32AsFloatBits(info._pad0, group == kNoMeshletDagGroup ? kMeshStreamingNoPage : pageOfGroup[group]);
			WriteU32AsFloatBits(info._pad1, child == kNoMeshletDagGroup ? kMeshStreamingNoChild : pageOfGroup[child]);
			std::memcpy(&cullInfos[newIndex], &info, sizeof(info));
		};
		for (size_t i = 0; i < root.clusters.size(); ++i)
		{
			writeCluster(root, i, rootElementBase);
		}
		// ページのクラスタのヘッダはページ先頭からの相対(実行時にスロット位置を足す。§6.2)。
		for (uint32_t p = 0; p < pageCount; ++p)
		{
			for (size_t i = 0; i < pageSections[p].clusters.size(); ++i)
			{
				writeCluster(pageSections[p], i, 0u);
			}
		}

		// LOD 表(DAG 経路は読まない。インスタンスレコードの lodsOffsetBytes 用に 1 行)。
		const StaticMeshMeshletLod lod{ .meshletOffset = 0, .meshletCount = clusterCount, .error = 0.0f };
		std::memcpy(block + rl.lodsOffset, &lod, sizeof(lod));
		// ストリーミングヘッダ {pageTableBase, streamKey, pageCount, flags}(前 2 つは実行時に書く)。
		const uint32_t streamHeader[4]{ 0u, 0u, pageCount,
			kMeshStreamingHeaderFlagPaged | kMeshStreamingHeaderFlagLeafMarker | (clusterBoxes ? kMeshStreamingHeaderFlagClusterBoxes : 0u) };
		std::memcpy(block + rl.streamHeaderOffset, streamHeader, sizeof(streamHeader));
		if (clusterBoxes)
		{
			// 新しいクラスタ番号の順(newIndexOf)。区画の端数は 0 のまま。
			auto* const boxes{ reinterpret_cast<MeshletOcclusionBox*>(block + rl.streamHeaderOffset + 16u) };
			for (uint32_t oldIndex = 0; oldIndex < static_cast<uint32_t>(mesh.meshlets.size()); ++oldIndex)
			{
				std::memcpy(&boxes[newIndexOf[oldIndex]], &mesh.meshletBoxes[oldIndex], sizeof(MeshletOcclusionBox));
			}
		}

		// ページ本体(頂点参照はページ内の頂点番号 = 実行時にスロットの頂点の先頭番号を足す)。
		uint64_t pageBytesTotal{ 0 };
		for (const ClusterSection& section : pageSections)
		{
			pageBytesTotal += section.ByteSize();
		}
		layout.pageData.assign(static_cast<size_t>(pageBytesTotal), std::byte{ 0 });
		uint32_t pageOffset{ 0 };
		for (uint32_t p = 0; p < pageCount; ++p)
		{
			const ClusterSection& section{ pageSections[p] };
			MeshStreamingPage& page{ layout.pages[p] };
			page.dataOffset = pageOffset;
			page.dataSize = static_cast<uint32_t>(section.ByteSize());
			page.firstCluster = pageFirstCluster[p];
			page.clusterCount = static_cast<uint32_t>(section.clusters.size());
			page.vertexRefCount = static_cast<uint32_t>(section.vertexRefs.size());
			page.triangleCount = static_cast<uint32_t>(section.triangles.size());
			page.vertexDataOffset = section.VertexDataOffset();
			page.vertexCount = static_cast<uint32_t>(section.vertices.size());
			WriteSection(mesh, section, quant, 0u, layout.pageData.data() + pageOffset);
			// 読み手(ページ導入)と同じ検査を書いた直後に掛ける(範囲表の壊れたページを cooked に書かない。MeshletMultiMaterialClusters.md F4-3)。
			uint32_t maxSlot{ 0 };
			for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
			{
				maxSlot = std::max(maxSlot, subMesh.materialSlot);
			}
			if (!ValidateMeshStreamingPage(page, Span<const std::byte>{ layout.pageData.data() + pageOffset, page.dataSize },
				Span<const StaticMeshMeshlet>{ headers + page.firstCluster, page.clusterCount }, maxSlot))
			{
				SetError(outError, "書いたページ " + std::to_string(p) + " が読み手の検査を通らない(範囲表・頂点参照・三角形)");
				return false;
			}
			pageOffset += page.dataSize;
		}

		// 代用形状(§4.4): 根の集合のうち、子グループが根に無い(または子が無い)クラスタ。submesh ごとに並べる。
		// 三角形ごとに slot(多材質なら範囲表、でなければヘッダ)→ その slot を持つ最小番号のサブメッシュ(決定的な逆引き)へ積む
		// (MeshletMultiMaterialClusters.md K7。粗い段のクラスタは材質をまたぐ)。
		const uint32_t subMeshCount{ static_cast<uint32_t>(mesh.subMeshes.size()) };
		std::vector<std::vector<uint32_t>> fallbackBySubMesh(subMeshCount);
		std::vector<std::pair<uint32_t, uint32_t>> subMeshOfSlot{}; // (slot, 最小のサブメッシュ番号)。slot 昇順
		for (uint32_t s = 0; s < subMeshCount; ++s)
		{
			subMeshOfSlot.emplace_back(mesh.subMeshes[s].materialSlot, s);
		}
		std::sort(subMeshOfSlot.begin(), subMeshOfSlot.end());
		const auto subMeshOf = [&](const uint32_t slot)
		{
			const auto it{ std::lower_bound(subMeshOfSlot.begin(), subMeshOfSlot.end(), std::pair<uint32_t, uint32_t>{ slot, 0u }) };
			return it != subMeshOfSlot.end() && it->first == slot ? it->second : subMeshCount;
		};
		for (size_t i = 0; i < root.clusters.size(); ++i)
		{
			const uint32_t oldIndex{ root.clusters[i] };
			const uint32_t child{ mesh.meshletChildGroup[oldIndex] };
			if (child != kNoMeshletDagGroup && groupInRoot[child] != 0)
			{
				continue; // より細かい集合が根にある
			}
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[oldIndex] };
			const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
			const uint32_t rangeCount{ MeshletMaterialTableWords(meshlet) };
			for (uint32_t r = 0; r < std::max(rangeCount, 1u); ++r)
			{
				const MeshletMaterialRange range{ rangeCount == 0
					? MeshletMaterialRange{ MeshletSingleMaterialSlot(meshlet), 0, triangleCount }
					: UnpackMeshletMaterialRange(root.triangles[root.triangleStart[i] + triangleCount + r]) };
				const uint32_t subMesh{ subMeshOf(range.slot) };
				if (subMesh >= subMeshCount || uint64_t{ range.firstTriangle } + range.triangleCount > triangleCount)
				{
					SetError(outError, "クラスタの slot に対応するサブメッシュが無い(または範囲表が壊れている)");
					return false;
				}
				for (uint32_t t = range.firstTriangle; t < range.firstTriangle + range.triangleCount; ++t)
				{
					const uint32_t packed{ root.triangles[root.triangleStart[i] + t] };
					for (uint32_t corner = 0; corner < 3; ++corner)
					{
						const uint32_t localVertex{ (packed >> (corner * 8)) & 0xFFu };
						fallbackBySubMesh[subMesh].push_back(rootVertexBase + root.vertexRefs[root.refStart[i] + localVertex]);
					}
				}
			}
		}
		layout.fallbackRanges.resize(subMeshCount);
		for (uint32_t s = 0; s < subMeshCount; ++s)
		{
			layout.fallbackRanges[s].firstIndex = static_cast<uint32_t>(layout.fallbackIndices.size());
			layout.fallbackRanges[s].indexCount = static_cast<uint32_t>(fallbackBySubMesh[s].size());
			layout.fallbackRanges[s].materialSlot = mesh.subMeshes[s].materialSlot;
			layout.fallbackIndices.insert(layout.fallbackIndices.end(), fallbackBySubMesh[s].begin(), fallbackBySubMesh[s].end());
		}
		layout.fallbackVertexCount = rootVertexBase + rl.vertexCount;

		outLayout = std::move(layout);
		return true;
	}

	bool PatchMeshStreamingPageForSlot(const MeshStreamingPage& page, const uint64_t slotOffsetFromBlock,
		const Span<std::byte> pageBytes, const Span<StaticMeshMeshlet> pageHeaders)
	{
		if (pageBytes.size() != page.dataSize || pageHeaders.size() != page.clusterCount
			|| (slotOffsetFromBlock % 16u) != 0 || slotOffsetFromBlock < kPackedMeshVertexHeaderBytes)
		{
			return false;
		}
		// 頂点番号 = (頂点の byte 位置 - 頂点ヘッダ) / 16(頂点 SRV = 根ブロックの先頭)。
		const uint64_t vertexBase{ (slotOffsetFromBlock + page.vertexDataOffset - kPackedMeshVertexHeaderBytes) / kPackedMeshVertexStride };
		// 4 B 単位の位置(メッシュレット SRV = 根ブロック +32)。
		const uint64_t elementBase{ (slotOffsetFromBlock - kPackedMeshVertexHeaderBytes) / 4u };
		if (vertexBase + page.vertexCount > 0xFFFFFFFFull || elementBase + page.vertexRefCount + page.triangleCount > 0xFFFFFFFFull
			|| static_cast<uint64_t>(page.vertexRefCount) * sizeof(uint32_t) > pageBytes.size())
		{
			return false;
		}
		auto* const refs{ reinterpret_cast<uint32_t*>(pageBytes.data()) };
		for (uint32_t i = 0; i < page.vertexRefCount; ++i)
		{
			refs[i] += static_cast<uint32_t>(vertexBase);
		}
		for (StaticMeshMeshlet& header : pageHeaders)
		{
			header.vertexOffset += static_cast<uint32_t>(elementBase);
			header.triangleOffset += static_cast<uint32_t>(elementBase);
		}
		return true;
	}

	bool ValidateMeshStreamingPage(const MeshStreamingPage& page, const Span<const std::byte> pageBytes,
		const Span<const StaticMeshMeshlet> pageHeaders, const uint32_t maxSlot)
	{
		const uint64_t refAndTriangleBytes{ (uint64_t{ page.vertexRefCount } + page.triangleCount) * sizeof(uint32_t) };
		if (pageBytes.size() != page.dataSize || pageHeaders.size() != page.clusterCount || refAndTriangleBytes > page.vertexDataOffset
			|| uint64_t{ page.vertexDataOffset } + uint64_t{ page.vertexCount } * kPackedMeshVertexStride != page.dataSize)
		{
			return false;
		}
		const auto* const words{ reinterpret_cast<const uint32_t*>(pageBytes.data()) };
		for (uint32_t i = 0; i < page.vertexRefCount; ++i)
		{
			if (words[i] >= page.vertexCount)
			{
				return false;
			}
		}
		for (const StaticMeshMeshlet& header : pageHeaders)
		{
			const uint32_t vertexCount{ header.counts & 0xFFu };
			const uint32_t triangleCount{ (header.counts >> 8) & 0xFFu };
			if (vertexCount == 0 || triangleCount == 0 || vertexCount > kMeshletMaxVerticesLimit || triangleCount > kMeshletMaxTriangles
				|| uint64_t{ header.vertexOffset } + vertexCount > page.vertexRefCount
				|| header.triangleOffset < page.vertexRefCount
				|| uint64_t{ header.triangleOffset } + triangleCount + MeshletMaterialTableWords(header) > uint64_t{ page.vertexRefCount } + page.triangleCount)
			{
				return false;
			}
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				const uint32_t packed{ words[header.triangleOffset + t] };
				if ((packed >> 24) != 0 || (packed & 0xFFu) >= vertexCount || ((packed >> 8) & 0xFFu) >= vertexCount
					|| ((packed >> 16) & 0xFFu) >= vertexCount)
				{
					return false;
				}
			}
		}
		// 範囲表(F4-3)。ヘッダの triangleOffset はページ先頭からの語位置(cook 時)= 区画 = ページの語全体。
		return ValidateMeshletMaterialTables(pageHeaders, Span<const uint32_t>{ words, page.vertexRefCount + page.triangleCount }, 0, maxSlot, nullptr);
	}

	bool ValidateMeshStreamingRootLayout(const MeshStreamingRootLayout& root, const uint32_t clusterCount, const uint64_t rootSize,
		const bool clusterBoxes)
	{
		const uint64_t viewOffset{ root.meshletViewOffset };
		const uint64_t lodsOffset{ root.lodsOffset };
		const uint64_t cullInfoOffset{ root.cullInfoOffset };
		const uint64_t streamHeaderOffset{ root.streamHeaderOffset };
		const uint64_t clusterDataOffset{ root.clusterDataOffset };
		const uint64_t vertexDataOffset{ root.vertexDataOffset };
		const uint64_t headersEnd{ viewOffset + uint64_t{ clusterCount } * sizeof(StaticMeshMeshlet) };
		const uint64_t cullInfoEnd{ cullInfoOffset + uint64_t{ clusterCount } * sizeof(MeshletCullInfo) };
		const uint64_t vertexDataEnd{ vertexDataOffset + uint64_t{ root.vertexCount } * kPackedMeshVertexStride };
		return clusterCount > 0
			&& viewOffset == kPackedMeshVertexHeaderBytes
			&& lodsOffset == headersEnd
			&& cullInfoOffset >= lodsOffset + sizeof(StaticMeshMeshletLod) && (cullInfoOffset % 16u) == 0
			&& streamHeaderOffset == cullInfoEnd
			&& clusterDataOffset == streamHeaderOffset + 16u + (clusterBoxes ? MeshletOcclusionBoxSectionBytes(clusterCount) : 0u)
			&& vertexDataOffset >= clusterDataOffset && (vertexDataOffset % 16u) == 0
			&& vertexDataEnd == rootSize
			&& (rootSize % 16u) == 0
			&& rootSize <= 0x7FFFFFFFull;
	}
}
