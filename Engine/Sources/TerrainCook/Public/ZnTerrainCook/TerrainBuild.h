#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <cstddef>
#include <cstdint>
#include <vector>

/**
* 地形 cook の純関数群(I/O なし。TerrainCookTests が直接検証する)。
* 高さの真実は float32(m)。セクタ切り出し/親ノード生成/量子化はすべてここで決定論的に行う。
*/
namespace zen
{
	enum class TerrainSourceFormat : uint32_t
	{
		Exr = 0,   // OpenEXR。R チャネル = 高さ(m。heightScale/offset を掛ける前の値)
		R16 = 1,   // ヘッダ無し LE u16 行優先。v / 65535(heightScale/offset で実高さ化)
		Png16 = 2, // PNG(16bit グレー推奨。8bit/RGB も可)。v / 65535
	};

	/**
	* 生ファイルバイト列を float 高さ場(行優先 top-left)へデコードする。
	* R16 は width/height が必須(ヘッダ無し)。EXR は無視され、実寸を返す。
	*/
	[[nodiscard]] bool DecodeTerrainHeightSource(
		Span<const std::byte> file, TerrainSourceFormat format, uint32_t width, uint32_t height,
		uint32_t& outWidth, uint32_t& outHeight, std::vector<float>& outHeights);

	/** マテリアル ID マップ(PNG 8/16bit グレー)を u8 ID(上位 8bit)へデコードする。 */
	[[nodiscard]] bool DecodeTerrainMaterialIdSource(
		Span<const std::byte> file, uint32_t& outWidth, uint32_t& outHeight, std::vector<uint8_t>& outIds);

	/** セクタ個数の自動決定: ceil((samples-1) / 256)(最低 1)。 */
	[[nodiscard]] inline uint32_t TerrainSectorsForSamples(uint32_t samples)
	{
		const uint32_t quads{ samples > 1 ? samples - 1 : 1 };
		return (quads + kTerrainQuadsPerNode - 1) / kTerrainQuadsPerNode;
	}

	/**
	* 全体高さ場から LOD0 セクタ (sx, sz) の 257² を切り出す。セクタ i は列 [i*256, i*256+256](境界共有)。
	* 範囲外はエッジ clamp(画像が 256*n+1 でない場合の穴埋め)。
	*/
	void SliceTerrainSector(
		const float* src, uint32_t srcWidth, uint32_t srcHeight,
		uint32_t sectorX, uint32_t sectorZ, float* out257);

	/** SliceTerrainSector の u8 版(マテリアル ID)。 */
	void SliceTerrainSectorU8(
		const uint8_t* src, uint32_t srcWidth, uint32_t srcHeight,
		uint32_t sectorX, uint32_t sectorZ, uint8_t* out257);

	/**
	* 4 子(257² 各。順 (x,z),(x+1,z),(x,z+1),(x+1,z+1))から親 257² を作る(奇数格子 2:1 間引き)。
	* 親サンプル (i,j) = 子の (2i, 2j)。境界サンプルは親格子上に厳密に乗る=頂点吸着でクラック無し。
	* 子が nullptr の象限(地形範囲外)は隣接象限の境界値で埋める(全部 nullptr は 0)。
	*/
	template<class T>
	void DownsampleTerrainNode(const T* c00, const T* c10, const T* c01, const T* c11, T* out257);

	/** float 高さ → u16(R16_UNORM)。(h - offset) / scale を [0,1] clamp して量子化。min/max も返す。 */
	void QuantizeTerrainHeights(
		Span<const float> heights, float offset, float scale, std::vector<uint16_t>& out,
		float& outMin, float& outMax);

	/** 高さ場全体の min/max(穴 = FLT_MAX は除外)。要素無しなら 0/0。 */
	void ComputeTerrainHeightRange(Span<const float> heights, float& outMin, float& outMax);

	/**
	* セクタ格子から quadtree ノード列を組み立てる(粗→細。ルート先頭)。
	* lodCount 段、LOD k のノード辺 = 2^k セクタ。範囲外セクタを含む親も生成する(子が無い象限は clamp)。
	* record の heightChunk/materialChunk は呼び側が bulk 行番号を詰める。childBase は nodes の index。
	*/
	struct TerrainNodeBuild final
	{
		std::vector<TerrainNodeRecord> nodes{};
		std::vector<std::vector<float>> nodeHeights{};     // 257² float(実高さ m)
		std::vector<std::vector<uint8_t>> nodeMaterials{}; // 257² u8(materialIds==nullptr なら空)
		uint32_t rootCount{ 0 };
	};
	[[nodiscard]] TerrainNodeBuild BuildTerrainNodes(
		const float* heightField, uint32_t width, uint32_t height,
		const uint8_t* materialIds /*nullable、同寸*/, uint32_t sectorsX, uint32_t sectorsZ, uint32_t lodCount);

	// ---- template 実装 ----
	template<class T>
	void DownsampleTerrainNode(const T* c00, const T* c10, const T* c01, const T* c11, T* out257)
	{
		constexpr uint32_t n{ kTerrainSamplesPerNode };
		constexpr uint32_t half{ kTerrainQuadsPerNode / 2 }; // 128
		const T* quads[4]{ c00, c10, c01, c11 };
		// 欠けた象限は「同じ行の隣」→「同じ列の隣」→「対角」の順で代替(境界値 clamp と同義)。
		const T* fallback[4]{ c10, c00, c11, c01 };
		const T* fallback2[4]{ c01, c11, c00, c10 };
		const T* fallback3[4]{ c11, c01, c10, c00 };
		for (uint32_t q = 0; q < 4; ++q)
		{
			if (quads[q] == nullptr) quads[q] = fallback[q];
			if (quads[q] == nullptr) quads[q] = fallback2[q];
			if (quads[q] == nullptr) quads[q] = fallback3[q];
		}
		for (uint32_t j = 0; j < n; ++j)
		{
			for (uint32_t i = 0; i < n; ++i)
			{
				// 親 (i,j) → 子格子上の (2i, 2j)。i<=128 は左側、それ以外は右側の子(境界 i=128 は両者で共有)。
				const uint32_t cx{ i <= half ? 0u : 1u };
				const uint32_t cz{ j <= half ? 0u : 1u };
				const uint32_t lx{ 2u * i - cx * kTerrainQuadsPerNode };
				const uint32_t lz{ 2u * j - cz * kTerrainQuadsPerNode };
				const T* child{ quads[cz * 2 + cx] };
				out257[j * n + i] = child != nullptr ? child[lz * n + lx] : T{};
			}
		}
	}
}
