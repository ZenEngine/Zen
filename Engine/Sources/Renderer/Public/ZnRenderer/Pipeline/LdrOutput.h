#pragma once
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <cstring>

namespace zen
{
	/**
	* SDR の最終出力(FrameFinalOutput::color)の形式。設計 = Docs/Design/HdrOutput.md §11。
	*  - 8 bit : B8G8R8A8_Unorm(既定。窓を持たない viewport・置き換え表示・HDR 表示の SDR の層も常にこれ)
	*  - 10 bit: R10G10B10A2_Unorm(SDR 表示の窓が 10 bit のバックバッファのとき = DisplayOutput::sdrBits == 10)
	* どちらも sRGB の形式ではない(符号化はシェーダ)。10 bit の α は 2 bit だが、SDR で FinalColor の α を読む所は無い
	* (HDR 表示の SDR の層は α を使うので 8 bit のまま)。
	*/
	[[nodiscard]] constexpr rhi::TextureFormat LdrOutputFormat(const DisplayOutput& display) noexcept
	{
		return !display.IsHdr() && display.sdrBits == 10 ? rhi::TextureFormat::R10G10B10A2_Unorm : rhi::TextureFormat::B8G8R8A8_Unorm;
	}

	/** 形式の 1 段の幅の逆数(2^bit - 1)。出力のディザの振れ幅に使う。B8G8R8A8 = 255 / R10G10B10A2 = 1023。 */
	[[nodiscard]] constexpr float LdrOutputLevels(const rhi::TextureFormat format) noexcept
	{
		return format == rhi::TextureFormat::R10G10B10A2_Unorm ? 1023.0f : 255.0f;
	}

	/**
	* FinalColor(LDR)へ描く PSO の 8 bit / 10 bit の 2 版。ctor で両方作り(実行時に初見の PSO を作らない)、記録時に
	* 描く先の形式で選ぶ(`For(graph.GetTextureDesc(target).format)`)。同じ過程で 8 bit の FinalColor(置き換え表示・
	* サムネイル)と 10 bit の FinalColor(10 bit の窓)が混ざるので、パスは両方を持つ。
	*/
	struct LdrPipelines final
	{
		rhi::PipelineHandle bgra8{};
		rhi::PipelineHandle rgb10a2{};

		[[nodiscard]] rhi::PipelineHandle For(const rhi::TextureFormat format) const noexcept
		{
			return format == rhi::TextureFormat::R10G10B10A2_Unorm ? rgb10a2 : bgra8;
		}
		[[nodiscard]] bool IsValid() const noexcept { return bgra8.IsValid() && rgb10a2.IsValid(); }
	};

	/** 10 bit の UNORM の値(0..1023)を最も近い 8 bit の値(0..255)へ。整数だけ = どの構成・どの機械でも同じ結果。 */
	[[nodiscard]] constexpr uint8_t Unorm10ToUnorm8(const uint32_t value) noexcept
	{
		return static_cast<uint8_t>(((value & 0x3FFu) * 255u + 511u) / 1023u);
	}

	/**
	* R10G10B10A2_Unorm の画素の並び(リトルエンディアンの 32 bit: R = bit 0..9 / G = 10..19 / B = 20..29 / A = 30..31)を
	* B8G8R8A8 の並び(撮影の受け手の約束)へ変換する。src と dst は同じでもよい(どちらも 4 B/画素)。
	* 撮影(スクリーンショット・viewport capture)が 10 bit の出力を 8 bit へ落とす唯一の方法(HdrOutput.md §11)。
	*/
	inline void ConvertRgb10A2ToBgra8(const uint8_t* src, uint8_t* dst, const uint32_t pixelCount) noexcept
	{
		for (uint32_t i{ 0 }; i < pixelCount; ++i)
		{
			uint32_t packed{ 0 };
			std::memcpy(&packed, src + static_cast<size_t>(i) * 4u, sizeof(packed));
			uint8_t* const out{ dst + static_cast<size_t>(i) * 4u };
			out[0] = Unorm10ToUnorm8(packed >> 20); // B
			out[1] = Unorm10ToUnorm8(packed >> 10); // G
			out[2] = Unorm10ToUnorm8(packed);       // R
			out[3] = static_cast<uint8_t>((packed >> 30) * 85u); // A(2 bit。撮影は読まない)
		}
	}

	/** desc の colorFormats[0] を 8 bit / 10 bit に差し替えて 2 版を作る(他の記述はそのまま)。 */
	[[nodiscard]] inline LdrPipelines CreateLdrPipelines(PsoCache& psoCache, rhi::GraphicsPipelineDesc desc)
	{
		LdrPipelines result{};
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		result.bgra8 = psoCache.GetOrCreate(desc);
		desc.colorFormats[0] = rhi::TextureFormat::R10G10B10A2_Unorm;
		result.rgb10a2 = psoCache.GetOrCreate(desc);
		return result;
	}
}
