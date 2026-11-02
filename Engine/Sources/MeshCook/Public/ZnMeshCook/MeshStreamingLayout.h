#pragma once
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// メッシュのページストリーミングの cook 形式(Docs/Design/MeshStreaming.md §4)。
// クラスタ LOD DAG(BuildMeshlets)を「常に常駐する根ブロック」と「64 KB 以下のページ」に分ける。
// 根ブロック・ページはどちらも **GPU に置く形そのまま**(頂点は 16 B パック済み)。実行時の書き換えは
// ページのスロット位置に依存する値(ページのクラスタヘッダの offset・ページの頂点参照)だけ(§4.5 / §6.2)。
namespace zen
{
	/** BuildMeshStreamingLayout の結果。paged == false = ページ化しない(従来の形式のまま)。 */
	struct MeshStreamingLayout final
	{
		bool paged{ false };
		uint32_t clusterCount{ 0 };
		uint32_t rootClusterCount{ 0 };       // 根の集合のクラスタ数(クラスタ番号 [0, rootClusterCount))
		std::vector<uint32_t> sourceClusterOf{}; // 新しいクラスタ番号 → 元の meshlets[] の番号(cook の検査・診断用。書き出さない)
		std::vector<std::byte> rootBlock{};   // 根ブロック(GPU に置く形。16 B の倍数)
		MeshStreamingRootLayout root{};
		std::vector<MeshStreamingPage> pages{};
		std::vector<uint32_t> dependencies{}; // ページ番号(各ページの依存は常にそのページより前)
		std::vector<std::byte> pageData{};    // 全ページの連結(GPU に置く形。頂点参照はページ内の頂点番号)
		std::vector<uint32_t> fallbackIndices{};           // 代用形状(頂点 SRV の先頭から数えた頂点番号)
		std::vector<StaticMeshSubMesh> fallbackRanges{};    // 代用形状の submesh 範囲(subMeshes と同じ番号・並び。空もある)
		// 頂点の量子化(根ブロックの頂点ヘッダと同じ値。BLAS の復元に使う)。
		float positionBias[3]{ 0.0f, 0.0f, 0.0f };
		float positionStep{ 0.0f };
		uint32_t fallbackVertexCount{ 0 }; // 代用形状が参照する頂点番号の上限 + 1
	};

	struct MeshStreamingBuildOptions final
	{
		uint32_t rootBudgetBytes{ kMeshStreamingDefaultRootBudgetBytes };
	};

	/**
	* クラスタ LOD DAG(BuildMeshlets 済み)をページ化する。ページ化しない条件(MeshStreaming.md §4.1)なら paged = false。
	* 前提が崩れた場合(グループがページに収まらない等)は false を返し outError に理由を書く(黙って直さない)。
	*/
	[[nodiscard]] bool BuildMeshStreamingLayout(const RenderMeshData& mesh, const MeshStreamingBuildOptions& options,
		MeshStreamingLayout& outLayout, std::string* outError = nullptr);

	/**
	* ページをスロットへ置くときの書き換え(MeshStreaming.md §6.2。実行時のストリーマとテストが共有する唯一の実装)。
	* slotOffsetFromBlock = 根ブロックの先頭からスロットの先頭までの byte 数(16 の倍数。プールの中でスロットは根より後ろ)。
	*  - pageBytes(ページ本体の写し): 頂点参照にスロットの頂点の先頭番号を足す
	*  - pageHeaders(このページのクラスタヘッダ = 根ブロックの [firstCluster, +clusterCount) の写し。cook 時はページ先頭からの相対):
	*    vertexOffset / triangleOffset にスロットの位置(メッシュレット SRV から数えた 4 B 単位)を足す
	* 失敗(大きさ違い・位置が境界に無い・桁あふれ)は false。
	*/
	[[nodiscard]] bool PatchMeshStreamingPageForSlot(const MeshStreamingPage& page, uint64_t slotOffsetFromBlock,
		Span<std::byte> pageBytes, Span<StaticMeshMeshlet> pageHeaders);

	/**
	* 根ブロックの区画の並び(MeshStreaming.md §4.5)が cook の規則どおりで、どの区画も根ブロックの中に収まるか。
	* 計算は 64 bit(壊れた offset の 32 bit の折り返しで範囲外を指したまま通さない)。読み手はこれを通ってから区画を指す。
	* clusterBoxes = ストリーミングヘッダの flags の bit1(kMeshStreamingHeaderFlagClusterBoxes)。立っていればヘッダの直後に箱の区画
	* (MeshletOcclusionBoxSectionBytes)があること、立っていなければ無いこと(bit と並びの食い違い = 破損)。
	*/
	[[nodiscard]] bool ValidateMeshStreamingRootLayout(const MeshStreamingRootLayout& root, uint32_t clusterCount, uint64_t rootSize,
		bool clusterBoxes);

	/**
	* 読み込んだページ本体(書き換え前)の中身を検証する(fail-loud。壊れたページを GPU に置かない)。
	* pageHeaders = このページのクラスタヘッダ(cook 時 = ページ先頭からの相対)。頂点参照がページの頂点数の中、
	* 各クラスタの区画が頂点参照・三角形の区画の中、三角形のクラスタ内の頂点番号がクラスタの頂点数の中であること。
	* 多材質クラスタは範囲表(三角形語の直後)が区画の中で不変条件を満たし、全 slot ≤ maxSlot(= サブメッシュの slot の最大)であること
	* (MeshletMultiMaterialClusters.md F3 / F4-3)。
	*/
	[[nodiscard]] bool ValidateMeshStreamingPage(const MeshStreamingPage& page, Span<const std::byte> pageBytes,
		Span<const StaticMeshMeshlet> pageHeaders, uint32_t maxSlot);
}
