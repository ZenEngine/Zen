#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;

	/**
	* RenderGraph 上の**部分領域コピー**パス群。RHI の TextureCopyRegion(0 = 残り)をそのまま受け、
	* 追跡用サブリソース範囲(mip × スライス)とアクセス宣言をここで正しく組む:
	*   - 転送先の領域が mip 全域を覆うなら Write(全上書き = 旧生産者は cull 対象)、
	*     部分領域なら ReadWrite(旧内容に依存 = 生産者を保持し新しい版を切る)。
	*   - 転送元は CopySrc で Read。
	*   - バッファ側は CopySrc/CopyDst のアクセス。転送先バッファへの部分書き込みは ReadWrite。
	* 実行はコンテキストの region 版コピー 1 呼び出し(スライス列は RHI 側でループ)。
	* 用途: 地形/仮想テクスチャのタイル更新、アトラス書き込み、部分リードバック、配列スライスの一括転送。
	*/

	/** TextureCopyRegion → グラフの追跡範囲(mip 1 段 × スライス列。3D テクスチャはスライス 1)。 */
	[[nodiscard]] ZNRENDERCORE_API RGTextureSubresourceRange ToSubresourceRange(
		const rhi::TextureDesc& desc, const rhi::TextureCopyRegion& region);

	/** 領域が対象 mip の全域(全スライス・全ピクセル・全深度)を覆うか。true なら全上書き扱いにできる。 */
	[[nodiscard]] ZNRENDERCORE_API bool CoversWholeSubresources(
		const rhi::TextureDesc& desc, const rhi::TextureCopyRegion& region);

	/**
	* テクスチャ間の部分領域コピー。寸法と slice 数は srcRegion で決まり、dstRegion は配置
	* (mip / firstSlice / x,y,z)だけを使う。両者は同一フォーマットであること(RHI が検証)。
	*/
	ZNRENDERCORE_API void AddCopyTextureRegionPass(RenderGraph& graph, const char8_t* name,
		RGTextureHandle dst, const rhi::TextureCopyRegion& dstRegion,
		RGTextureHandle src, const rhi::TextureCopyRegion& srcRegion);

	/**
	* バッファ → テクスチャ部分領域。バッファ側のレイアウトは Device::GetTextureUploadLayout(texture, region)
	* に従うこと(行ピッチ 256 整列・srcOffset とスライス間隔は 512 整列)。
	*/
	ZNRENDERCORE_API void AddCopyBufferToTextureRegionPass(RenderGraph& graph, const char8_t* name,
		RGTextureHandle dst, const rhi::TextureCopyRegion& dstRegion,
		RGBufferHandle src, uint64_t srcOffset);

	/**
	* テクスチャ部分領域 → バッファ(部分リードバック)。dstOffset は 512 整列。バッファへは部分書き込み
	* として ReadWrite 宣言する(同じバッファの他領域を別パスが埋める使い方を壊さない)。
	*/
	ZNRENDERCORE_API void AddCopyTextureToBufferRegionPass(RenderGraph& graph, const char8_t* name,
		RGBufferHandle dst, uint64_t dstOffset,
		RGTextureHandle src, const rhi::TextureCopyRegion& srcRegion);
}
