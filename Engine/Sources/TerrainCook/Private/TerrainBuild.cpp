// 決定性: このモジュールの純関数は GPU(precise)とバイト一致する契約なので、プロジェクト既定の /fp:fast を
// TU 単位で外す(縮約 FMA・再結合を禁止)。ProceduralLandscape.md §3.2/§4.3。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnImageExr/ExrDecode.h>
#include <ZnImage/HeightmapDecode.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace zen
{
	bool DecodeTerrainHeightSource(
		Span<const std::byte> file, TerrainSourceFormat format, uint32_t width, uint32_t height,
		uint32_t& outWidth, uint32_t& outHeight, std::vector<float>& outHeights)
	{
		switch (format)
		{
		case TerrainSourceFormat::Exr:
		{
			std::vector<float> rgba{};
			if (!DecodeExrToRgba32f(file.data(), file.size(), outWidth, outHeight, rgba))
			{
				return false;
			}
			const size_t count{ static_cast<size_t>(outWidth) * outHeight };
			outHeights.resize(count);
			for (size_t i = 0; i < count; ++i)
			{
				outHeights[i] = rgba[i * 4];
			}
			return count > 0;
		}
		case TerrainSourceFormat::R16:
		{
			const size_t count{ static_cast<size_t>(width) * height };
			if (count == 0 || file.size() < count * 2)
			{
				return false;
			}
			outWidth = width;
			outHeight = height;
			outHeights.resize(count);
			const auto* src{ reinterpret_cast<const uint8_t*>(file.data()) };
			for (size_t i = 0; i < count; ++i)
			{
				const uint16_t v{ static_cast<uint16_t>(src[i * 2] | (static_cast<uint16_t>(src[i * 2 + 1]) << 8)) };
				outHeights[i] = static_cast<float>(v) / 65535.0f;
			}
			return true;
		}
		case TerrainSourceFormat::Png16:
		{
			std::vector<uint16_t> gray{};
			if (!DecodePngGray16(file, outWidth, outHeight, gray))
			{
				return false;
			}
			outHeights.resize(gray.size());
			for (size_t i = 0; i < gray.size(); ++i)
			{
				outHeights[i] = static_cast<float>(gray[i]) / 65535.0f;
			}
			return !gray.empty();
		}
		default:
			return false;
		}
	}

	bool DecodeTerrainMaterialIdSource(
		Span<const std::byte> file, uint32_t& outWidth, uint32_t& outHeight, std::vector<uint8_t>& outIds)
	{
		std::vector<uint16_t> gray{};
		if (!DecodePngGray16(file, outWidth, outHeight, gray))
		{
			return false;
		}
		outIds.resize(gray.size());
		for (size_t i = 0; i < gray.size(); ++i)
		{
			// 8bit ソースは DecodePngGray16 が ×257 に拡張している(v≥1 なら ≥257)。16bit ソースに ID 0..255 を
			// そのまま描いた場合は値が 256 未満なので、その値を ID とする。
			const uint16_t v{ gray[i] };
			outIds[i] = static_cast<uint8_t>(v >= 256 ? v / 257 : v);
		}
		return true;
	}

	namespace
	{
		template<class T>
		void SliceImpl(const T* src, uint32_t srcWidth, uint32_t srcHeight,
			uint32_t sectorX, uint32_t sectorZ, T* out)
		{
			constexpr uint32_t n{ kTerrainSamplesPerNode };
			for (uint32_t j = 0; j < n; ++j)
			{
				const uint32_t sz{ (std::min)(sectorZ * kTerrainQuadsPerNode + j, srcHeight - 1) };
				for (uint32_t i = 0; i < n; ++i)
				{
					const uint32_t sx{ (std::min)(sectorX * kTerrainQuadsPerNode + i, srcWidth - 1) };
					out[j * n + i] = src[static_cast<size_t>(sz) * srcWidth + sx];
				}
			}
		}
	}

	void SliceTerrainSector(const float* src, uint32_t srcWidth, uint32_t srcHeight,
		uint32_t sectorX, uint32_t sectorZ, float* out257)
	{
		SliceImpl(src, srcWidth, srcHeight, sectorX, sectorZ, out257);
	}

	void SliceTerrainSectorU8(const uint8_t* src, uint32_t srcWidth, uint32_t srcHeight,
		uint32_t sectorX, uint32_t sectorZ, uint8_t* out257)
	{
		SliceImpl(src, srcWidth, srcHeight, sectorX, sectorZ, out257);
	}

	void ComputeTerrainHeightRange(Span<const float> heights, float& outMin, float& outMax)
	{
		float lo{ FLT_MAX };
		float hi{ -FLT_MAX };
		for (const float h : heights)
		{
			if (h >= FLT_MAX) continue; // 穴
			lo = (std::min)(lo, h);
			hi = (std::max)(hi, h);
		}
		if (lo > hi) { lo = hi = 0.0f; }
		outMin = lo;
		outMax = hi;
	}

	void QuantizeTerrainHeights(Span<const float> heights, float offset, float scale,
		std::vector<uint16_t>& out, float& outMin, float& outMax)
	{
		ComputeTerrainHeightRange(heights, outMin, outMax);
		out.resize(heights.size());
		const float inv{ scale != 0.0f ? 1.0f / scale : 0.0f };
		for (size_t i = 0; i < heights.size(); ++i)
		{
			const float h{ heights[i] >= FLT_MAX ? outMin : heights[i] };
			const float t{ std::clamp((h - offset) * inv, 0.0f, 1.0f) };
			// 丸めは「+0.5 して切り捨て」(GPU の TerrainEditCompose と同じ式。HLSL round は偶数丸めなので使わない)。
			out[i] = static_cast<uint16_t>(t * 65535.0f + 0.5f);
		}
	}

	TerrainNodeBuild BuildTerrainNodes(
		const float* heightField, uint32_t width, uint32_t height,
		const uint8_t* materialIds, uint32_t sectorsX, uint32_t sectorsZ, uint32_t lodCount)
	{
		constexpr size_t kSamples{ static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode };
		TerrainNodeBuild build{};
		lodCount = (std::max)(lodCount, 1u);

		// LOD 段ごとの格子サイズ(切り上げ)と、(lod, x, z) → node index。
		std::vector<uint32_t> gridW(lodCount), gridH(lodCount);
		std::vector<std::vector<uint32_t>> indexOf(lodCount);
		for (uint32_t lod = 0; lod < lodCount; ++lod)
		{
			const uint32_t span{ 1u << lod };
			gridW[lod] = (sectorsX + span - 1) / span;
			gridH[lod] = (sectorsZ + span - 1) / span;
			indexOf[lod].assign(static_cast<size_t>(gridW[lod]) * gridH[lod], kTerrainInvalidNode);
		}

		// 粗→細で record を採番(ルート先頭)。高さは細→粗で作るので、先に index だけ確定する。
		for (uint32_t lodPlus = lodCount; lodPlus > 0; --lodPlus)
		{
			const uint32_t lod{ lodPlus - 1 };
			for (uint32_t z = 0; z < gridH[lod]; ++z)
			{
				for (uint32_t x = 0; x < gridW[lod]; ++x)
				{
					indexOf[lod][z * gridW[lod] + x] = static_cast<uint32_t>(build.nodes.size());
					TerrainNodeRecord rec{};
					rec.lod = lod;
					rec.gridX = static_cast<int32_t>(x);
					rec.gridZ = static_cast<int32_t>(z);
					build.nodes.push_back(rec);
				}
			}
		}
		build.rootCount = gridW[lodCount - 1] * gridH[lodCount - 1];
		build.nodeHeights.resize(build.nodes.size());
		if (materialIds != nullptr) build.nodeMaterials.resize(build.nodes.size());

		// LOD0: スライス。
		for (uint32_t z = 0; z < gridH[0]; ++z)
		{
			for (uint32_t x = 0; x < gridW[0]; ++x)
			{
				const uint32_t idx{ indexOf[0][z * gridW[0] + x] };
				build.nodeHeights[idx].resize(kSamples);
				SliceTerrainSector(heightField, width, height, x, z, build.nodeHeights[idx].data());
				if (materialIds != nullptr)
				{
					build.nodeMaterials[idx].resize(kSamples);
					SliceTerrainSectorU8(materialIds, width, height, x, z, build.nodeMaterials[idx].data());
				}
			}
		}
		// LOD1..: 子 4 個から間引き。childBase を張る。
		for (uint32_t lod = 1; lod < lodCount; ++lod)
		{
			for (uint32_t z = 0; z < gridH[lod]; ++z)
			{
				for (uint32_t x = 0; x < gridW[lod]; ++x)
				{
					const uint32_t idx{ indexOf[lod][z * gridW[lod] + x] };
					const auto child{ [&](uint32_t dx, uint32_t dz) -> uint32_t {
						const uint32_t cx{ x * 2 + dx };
						const uint32_t cz{ z * 2 + dz };
						if (cx >= gridW[lod - 1] || cz >= gridH[lod - 1]) return kTerrainInvalidNode;
						return indexOf[lod - 1][cz * gridW[lod - 1] + cx];
					} };
					const uint32_t c[4]{ child(0, 0), child(1, 0), child(0, 1), child(1, 1) };
					// 子は採番順に連続しているので childBase = c[0](欠けた象限は範囲外=読み手が gridW で判定)。
					build.nodes[idx].childBase = c[0];
					const auto heightsOf{ [&](uint32_t ci) -> const float* {
						return ci == kTerrainInvalidNode ? nullptr : build.nodeHeights[ci].data();
					} };
					build.nodeHeights[idx].resize(kSamples);
					DownsampleTerrainNode(heightsOf(c[0]), heightsOf(c[1]), heightsOf(c[2]), heightsOf(c[3]),
						build.nodeHeights[idx].data());
					if (materialIds != nullptr)
					{
						const auto matOf{ [&](uint32_t ci) -> const uint8_t* {
							return ci == kTerrainInvalidNode ? nullptr : build.nodeMaterials[ci].data();
						} };
						build.nodeMaterials[idx].resize(kSamples);
						DownsampleTerrainNode(matOf(c[0]), matOf(c[1]), matOf(c[2]), matOf(c[3]),
							build.nodeMaterials[idx].data());
					}
				}
			}
		}
		for (size_t i = 0; i < build.nodes.size(); ++i)
		{
			ComputeTerrainHeightRange(
				Span<const float>{ build.nodeHeights[i].data(), build.nodeHeights[i].size() },
				build.nodes[i].minHeight, build.nodes[i].maxHeight);
		}
		return build;
	}
}
