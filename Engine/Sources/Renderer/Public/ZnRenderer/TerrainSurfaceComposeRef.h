#pragma once
#include <ZnCore/Containers/Span.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace zen
{
	/**
	* 地形 地表合成の **CPU 参照実装**(ZnShaders/Terrain/SurfaceCompose.slang と同式。Docs/Design/TerrainSurfaceComposite.md §3)。
	* テクスチャ無し(パレット色)の経路を厳密に鏡写しする。RendererTests TerrainSurfaceCompose.* が GPU 合成の出力と
	* ±1 LSB で突き合わせる。**式を変えるときは Slang と対で変える。**
	*/
	inline constexpr uint32_t kTerrainSurfaceTexels{ 512 };  // 内側テクセル数(LOD0 で 25cm/texel)
	inline constexpr uint32_t kTerrainSurfaceGutter{ 1 };    // 周囲のガター(隣ノードの内容)
	inline constexpr uint32_t kTerrainSurfaceSize{ kTerrainSurfaceTexels + 2 * kTerrainSurfaceGutter }; // 514
	inline constexpr uint32_t kTerrainSurfaceQuads{ 256 };   // MaterialID = 頂点整列 257²

	/** 参照実装の層(テクスチャ無し前提: albedo = パレット色、他は定数)。 */
	struct TerrainSurfaceRefLayer final
	{
		float albedo[3]{ 0.32f, 0.42f, 0.20f };
		float height{ 0.5f };
		float ao{ 1.0f };
		float roughness{ 0.9f };
		float metallic{ 0.0f };
		float heightBlendSharpness{ 0.2f };
	};

	struct TerrainSurfaceRefTexel final
	{
		float albedo[3]{};
		float height{};
		float ao{};
		float roughness{};
		float metallic{};
		float normalTs[3]{ 0.0f, 0.0f, 1.0f };
		uint32_t dominantLayer{};
	};

	/** Slang TerrainLayerPaletteColor と同値。 */
	inline void TerrainSurfacePaletteColor(const uint32_t layerIndex, float out[3])
	{
		static constexpr float kPalette[4][3]{ { 0.32f, 0.42f, 0.20f }, { 0.45f, 0.38f, 0.28f }, { 0.55f, 0.55f, 0.52f }, { 0.85f, 0.85f, 0.88f } };
		out[0] = kPalette[layerIndex & 3][0];
		out[1] = kPalette[layerIndex & 3][1];
		out[2] = kPalette[layerIndex & 3][2];
	}

	/** Slang TerrainLayerErrorColor と同値(層 index 超過の可視化)。 */
	inline void TerrainSurfaceErrorColor(const uint32_t layerIndex, float out[3])
	{
		out[0] = 0.3f + 0.1f * static_cast<float>(layerIndex % 5);
		out[1] = 0.2f;
		out[2] = 0.3f + 0.1f * static_cast<float>(layerIndex % 3);
	}

	/**
	* 4 近傍 ID + 双一次重みの高さブレンド(Slang BlendTerrainLayers と同式)。layers は層テーブル(index = 層 ID)。
	*/
	inline TerrainSurfaceRefTexel BlendTerrainLayersRef(const Span<const TerrainSurfaceRefLayer> layers, const uint32_t ids[4], const float w[4])
	{
		uint32_t uniqueIds[4]{};
		float uniqueW[4]{};
		uint32_t uniqueCount{ 0 };
		for (uint32_t k = 0; k < 4; ++k)
		{
			bool merged{ false };
			for (uint32_t u = 0; u < uniqueCount; ++u)
			{
				if (uniqueIds[u] == ids[k])
				{
					uniqueW[u] += w[k];
					merged = true;
					break;
				}
			}
			if (!merged)
			{
				uniqueIds[uniqueCount] = ids[k];
				uniqueW[uniqueCount] = w[k];
				++uniqueCount;
			}
		}
		struct Sample final { float albedo[3]; float height, ao, roughness, metallic; float normal[3]; };
		Sample samples[4]{};
		float sharps[4]{};
		float maxScore{ -1e30f };
		for (uint32_t u = 0; u < uniqueCount; ++u)
		{
			Sample& s{ samples[u] };
			s.normal[0] = 0.0f; s.normal[1] = 0.0f; s.normal[2] = 1.0f;
			sharps[u] = 0.2f;
			if (uniqueIds[u] < layers.size())
			{
				const TerrainSurfaceRefLayer& layer{ layers[uniqueIds[u]] };
				TerrainSurfacePaletteColor(uniqueIds[u], s.albedo);
				s.height = layer.height;
				s.ao = layer.ao;
				s.roughness = layer.roughness;
				s.metallic = layer.metallic;
				sharps[u] = (std::max)(layer.heightBlendSharpness, 0.01f);
			}
			else
			{
				TerrainSurfaceErrorColor(uniqueIds[u], s.albedo);
				s.height = 0.5f;
				s.ao = 1.0f;
				s.roughness = 0.9f;
				s.metallic = 0.0f;
			}
			maxScore = (std::max)(maxScore, s.height / sharps[u]);
		}
		TerrainSurfaceRefTexel o{};
		o.normalTs[2] = 0.0f;
		o.dominantLayer = ids[0];
		float total{ 0.0f };
		float best{ -1.0f };
		for (uint32_t u = 0; u < uniqueCount; ++u)
		{
			const Sample& s{ samples[u] };
			const float bw{ uniqueW[u] * std::exp(s.height / sharps[u] - maxScore) };
			for (int c = 0; c < 3; ++c) { o.albedo[c] += s.albedo[c] * bw; o.normalTs[c] += s.normal[c] * bw; }
			o.height += s.height * bw;
			o.ao += s.ao * bw;
			o.roughness += s.roughness * bw;
			o.metallic += s.metallic * bw;
			total += bw;
			if (bw > best)
			{
				best = bw;
				o.dominantLayer = uniqueIds[u];
			}
		}
		const float inv{ total > 0.0f ? 1.0f / total : 1.0f };
		for (int c = 0; c < 3; ++c) o.albedo[c] *= inv;
		o.height *= inv;
		o.ao *= inv;
		o.roughness *= inv;
		o.metallic *= inv;
		const float len{ std::sqrt(o.normalTs[0] * o.normalTs[0] + o.normalTs[1] * o.normalTs[1] + o.normalTs[2] * o.normalTs[2]) };
		if (len > 1e-6f) { for (int c = 0; c < 3; ++c) o.normalTs[c] /= len; }
		else { o.normalTs[0] = 0.0f; o.normalTs[1] = 0.0f; o.normalTs[2] = 1.0f; }
		return o;
	}

	/**
	* ガター込みテクセル (tx, ty) の合成(Slang ComposeTerrainSurfaceTexel と同式)。
	* fetchId(ix, iz) は拡張範囲(-1 .. 257)の MaterialID(隣ノードの解決を含む。Slang LoadTerrainMaterialId と同じ規則で
	* 呼び側が用意する)。
	*/
	template <class FetchId>
	[[nodiscard]] TerrainSurfaceRefTexel ComposeTerrainSurfaceTexelRef(const int32_t tx, const int32_t ty,
		const uint32_t texels, const uint32_t gutter, const Span<const TerrainSurfaceRefLayer> layers, FetchId&& fetchId)
	{
		const float u{ (static_cast<float>(tx) - static_cast<float>(gutter) + 0.5f) / static_cast<float>(texels) };
		const float v{ (static_cast<float>(ty) - static_cast<float>(gutter) + 0.5f) / static_cast<float>(texels) };
		const float idX{ u * static_cast<float>(kTerrainSurfaceQuads) };
		const float idZ{ v * static_cast<float>(kTerrainSurfaceQuads) };
		const int32_t i0{ static_cast<int32_t>(std::floor(idX)) };
		const int32_t j0{ static_cast<int32_t>(std::floor(idZ)) };
		const float fx{ idX - static_cast<float>(i0) };
		const float fz{ idZ - static_cast<float>(j0) };
		const uint32_t ids[4]{ fetchId(i0, j0), fetchId(i0 + 1, j0), fetchId(i0, j0 + 1), fetchId(i0 + 1, j0 + 1) };
		const float w[4]{ (1.0f - fx) * (1.0f - fz), fx * (1.0f - fz), (1.0f - fx) * fz, fx * fz };
		return BlendTerrainLayersRef(layers, ids, w);
	}

	/** 8bit unorm への丸め(GPU の RGBA8 UAV 書きと同じ round)。 */
	[[nodiscard]] inline uint8_t TerrainSurfaceToUnorm8(const float v)
	{
		return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
	}
}
