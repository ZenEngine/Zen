#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include "RenderGraphHandle.h"
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;

	/**
	* パス実行時に仮想ハンドルを物理リソースへ解決するためのビュー。
	* Execute中(Devirtualize後)にのみ有効。
	*/
	class ZNRENDERCORE_API RenderGraphRegistry final
	{
	public:
		explicit RenderGraphRegistry(const RenderGraph& renderGraph)
			: _renderGraph{ renderGraph }
		{
		}

		RenderGraphRegistry(const RenderGraphRegistry&) = delete;
		RenderGraphRegistry& operator=(const RenderGraphRegistry&) = delete;

		[[nodiscard]] rhi::TextureHandle GetTexture(RGTextureHandle handle) const;
		[[nodiscard]] const rhi::TextureDesc& GetTextureDesc(RGTextureHandle handle) const;

		/**
		* buffer を宣言済みアクセストークンから解決する。トークンは builder.Read/Write が返したもののみ有効で、
		* 世代不一致(別フレーム/別グラフの stale トークン)は assert する。read↔write の取り違えは型で弾かれる
		* (GetSrvIndex は read トークン専用、GetUavIndex は write トークン専用)。GetBuffer は copy/indirect 用で
		* read/write どちらも受ける。SRV/UAV クラスの細分は runtime assert。
		*/
		[[nodiscard]] rhi::BufferHandle GetBuffer(RGBufferReadAccess token) const;
		[[nodiscard]] rhi::BufferHandle GetBuffer(RGBufferWriteAccess token) const;
		[[nodiscard]] uint32_t GetSrvIndex(RGBufferReadAccess token) const;
		[[nodiscard]] uint32_t GetUavIndex(RGBufferWriteAccess token) const;

	private:
		[[nodiscard]] rhi::BufferHandle ResolveBuffer(uint16_t bufferIndex, uint32_t graphGeneration) const;

	public:

		/**
		* ビューの bindless ディスクリプタ index を返す(シェーダへルート定数で渡す)。
		* ビューのサブリソース範囲・色空間はデバイス側でキャッシュされる(GetOrCreate)。
		*/
		[[nodiscard]] uint32_t GetSrvIndex(RGTextureSRV view) const;
		[[nodiscard]] uint32_t GetUavIndex(RGTextureUAV view) const;

	private:
		const RenderGraph& _renderGraph;
	};
}
