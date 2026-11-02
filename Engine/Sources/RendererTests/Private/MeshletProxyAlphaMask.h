#pragma once

// 代理の物差し(MeshletProxyMetricTest.cpp。Docs/Design/MeshletCookQuality.md §59)が Masked のマテリアルを抜くための部品。
// 判定は cook が解析したマスクの式(MaterialProduct::rtSources = レイトレースの抜きと同じ形: テクスチャの 1 成分 × 動的係数 × 定数 と、
// しきい値 OpacityMaskClipValue)を使う。形に合わないマテリアル(status 0)はレイトレースと同じく不透明として描く。
// テクスチャは cooked の product の mip(長辺 maxMaskSize 以下の最大の段)を CPU で戻して最近傍で引く。
#include <ZnCore/Misc/Guid.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace zen::test
{
	/** 1 マテリアルの抜き。Passes(u, v) = 描く(マスクの値 ≥ しきい値)。 */
	struct ProxyAlphaMask final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<uint8_t> values{}; // 選んだ成分(0..255)。行優先・左上原点。空 = テクスチャ項なし(値 = 1)
		uint8_t uvSet{ 0 };
		float scale{ 1.0f };           // 動的係数 × 定数
		float clip{ 0.3333f };
		uint8_t addressMode{ 0 };      // 0 = Wrap / 1 = Clamp / 2 = Mirror
		bool multiplyVertexAlpha{ false }; // 頂点カラーの A を掛ける(glTF の取り込みの形と推定したもの)

		[[nodiscard]] bool Passes(float u, float v, float vertexAlpha = 1.0f) const;
	};

	enum class ProxyMaterialKind : uint8_t
	{
		Opaque,
		Masked,           // 抜きを描く(mask が有効)
		MaskedUnanalyzed, // Masked だが式の形が解析できない(レイトレースと同じく不透明として描く)
		Missing,          // cooked に無い・読めない(不透明として描く)
	};

	struct ProxyMaterial final
	{
		ProxyMaterialKind kind{ ProxyMaterialKind::Missing };
		std::optional<ProxyAlphaMask> mask{};
		std::string note{}; // 診断(どの段で読めなかったか・テクスチャの形式)
	};

	/** cooked のファイル名(C# の Guid.ToString() と同じ並び。C++ の Guid::ToString() とはバイトの並びが違う)。 */
	[[nodiscard]] std::string CookedFileStem(const Guid& guid);

	/** cookedDir(<guid>.znasset と cas/ が並ぶフォルダ)からマテリアル(インスタンスなら根も)を読み、抜きを作る。 */
	[[nodiscard]] ProxyMaterial LoadProxyMaterial(const std::filesystem::path& cookedDir, const Guid& material, uint32_t maxMaskSize);

	/** cooked のメッシュ product の既定マテリアル(slot 順)。読めなければ空。 */
	[[nodiscard]] std::vector<Guid> LoadMeshDefaultMaterials(const std::filesystem::path& cookedDir, const Guid& mesh);
	[[nodiscard]] std::vector<Guid> LoadMeshDefaultMaterialsFromFile(const std::filesystem::path& file);

	/** BC1 / BC3 / BC4 / BC5 / RGBA8 の 4×4 ブロックを RGBA8 × 16 へ戻す(TextureProductFormat の数値)。対応外の形式は false。 */
	[[nodiscard]] bool DecodeTextureBlock(uint32_t format, const uint8_t* block, uint8_t out[16][4]);
}
