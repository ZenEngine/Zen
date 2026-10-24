#pragma once
#include <cstdint>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	/**
	* RenderGraph内の仮想リソースを指すハンドル。**リソースの同一性のみ**を表す(version-less)。
	* 書き込み順序・依存関係はグラフ内部のバージョン追跡(宣言順)が担い、外部 API には現れない。
	*/
	template<typename Tag>
	struct TRenderGraphHandle final
	{
		static constexpr uint16_t InvalidIndex{ 0xFFFF };

		uint16_t index{ InvalidIndex };

		[[nodiscard]] constexpr bool IsValid() const noexcept { return index != InvalidIndex; }
		[[nodiscard]] constexpr bool operator==(const TRenderGraphHandle&) const noexcept = default;
	};

	using RGTextureHandle = TRenderGraphHandle<struct RGTextureTag>;
	using RGBufferHandle = TRenderGraphHandle<struct RGBufferTag>;

	/**
	* buffer の「宣言済みアクセストークン」。builder.Read が RGBufferReadAccess を、Write/ReadWrite が
	* RGBufferWriteAccess を返し、execute 側の registry 解決へ渡す。Texture の RGTextureSRV/UAV に相当する
	* execute 用ハンドル(buffer は subresource を持たないのでレンジは無い)。read/write を**型で分離**し、
	* GetSrvIndex は read トークン・GetUavIndex は write トークンしか受けない(取り違えをコンパイル時に弾く)。
	* 宣言した access(SRV/CopySrc 等の細分は runtime assert)と生成元グラフの世代を持ち歩き、registry 解決時に
	* 別フレーム/別グラフの stale トークン(世代不一致)を検出する。
	* Create/Import が返す RGBufferHandle は「リソースの同一性」で、こちらは「宣言したアクセス」。
	*/
	template<typename Tag>
	struct TRGBufferAccess final
	{
		static constexpr uint16_t InvalidIndex{ 0xFFFF };

		static constexpr uint32_t InvalidGeneration{ 0 }; // どのグラフにも属さない(RenderGraph の世代は 1 から採番)

		uint16_t bufferIndex{ InvalidIndex };   // グラフ内のバッファの添字(0 は有効な添字なので無効は 0xFFFF)
		rhi::PipelineAccess access{ rhi::PipelineAccess::Undefined };
		uint32_t graphGeneration{ InvalidGeneration }; // 生成元グラフの世代(registry 解決時に一致を確かめる)

		/** builder.Read/Write が作ったトークンか(添字と世代の両方が入っている)。 */
		[[nodiscard]] constexpr bool IsValid() const noexcept
		{
			return bufferIndex != InvalidIndex && graphGeneration != InvalidGeneration;
		}
	};

	using RGBufferReadAccess = TRGBufferAccess<struct RGBufferReadTag>;   // Read が返す(GetSrvIndex/GetBuffer)
	using RGBufferWriteAccess = TRGBufferAccess<struct RGBufferWriteTag>; // Write/ReadWrite が返す(GetUavIndex/GetBuffer)

	/**
	* RenderGraph内のテクスチャ**ビュー**を指すハンドル(SRV/UAV/RTV/DSV で型分離)。
	* ビュー = (元テクスチャ, ビュー種別, サブリソース範囲, 色空間) のレコードで、
	* RenderGraph::CreateSRV/CreateUAV/CreateRTV/CreateDSV が発行する。
	* パスのアクセス宣言(builder.Read/Write/UseColorTarget/UseDepthTarget)はビュー単位で行い、
	* 依存追跡・バリアはビューのサブリソース範囲の重なりで判定される。
	*/
	template<typename Tag>
	struct TRenderGraphViewHandle final
	{
		static constexpr uint16_t InvalidIndex{ 0xFFFF };

		uint16_t index{ InvalidIndex };

		[[nodiscard]] constexpr bool IsValid() const noexcept { return index != InvalidIndex; }
		[[nodiscard]] constexpr bool operator==(const TRenderGraphViewHandle&) const noexcept = default;
	};

	using RGTextureSRV = TRenderGraphViewHandle<struct RGTextureSrvTag>;
	using RGTextureUAV = TRenderGraphViewHandle<struct RGTextureUavTag>;
	using RGTextureRTV = TRenderGraphViewHandle<struct RGTextureRtvTag>;
	using RGTextureDSV = TRenderGraphViewHandle<struct RGTextureDsvTag>;

	/**
	* テクスチャビューのサブリソース範囲(mip × array slice)。count 0 = base から残り全部。
	* cube 面は array slice として指定する。既定値 = 全サブリソース。
	*/
	struct RGTextureSubresourceRange final
	{
		uint16_t baseMip{ 0 };
		uint16_t mipCount{ 0 };    // 0 = baseMip から残り全部
		uint16_t baseSlice{ 0 };
		uint16_t sliceCount{ 0 };  // 0 = baseSlice から残り全部

		[[nodiscard]] static constexpr RGTextureSubresourceRange All() noexcept
		{
			return {};
		}
		/** 単一 mip(全 slice)。 */
		[[nodiscard]] static constexpr RGTextureSubresourceRange Mip(uint16_t mip) noexcept
		{
			return { .baseMip = mip, .mipCount = 1 };
		}
		[[nodiscard]] static constexpr RGTextureSubresourceRange Mips(uint16_t baseMip, uint16_t mipCount) noexcept
		{
			return { .baseMip = baseMip, .mipCount = mipCount };
		}
		/** 単一 slice(全 mip)。 */
		[[nodiscard]] static constexpr RGTextureSubresourceRange Slice(uint16_t slice) noexcept
		{
			return { .baseSlice = slice, .sliceCount = 1 };
		}
		[[nodiscard]] static constexpr RGTextureSubresourceRange Slices(uint16_t baseSlice, uint16_t sliceCount) noexcept
		{
			return { .baseSlice = baseSlice, .sliceCount = sliceCount };
		}
		/** 単一 mip × 単一 slice(cube 面のレンダーターゲット等)。 */
		[[nodiscard]] static constexpr RGTextureSubresourceRange MipSlice(uint16_t mip, uint16_t slice) noexcept
		{
			return { .baseMip = mip, .mipCount = 1, .baseSlice = slice, .sliceCount = 1 };
		}

		[[nodiscard]] constexpr bool operator==(const RGTextureSubresourceRange&) const noexcept = default;
	};
}
