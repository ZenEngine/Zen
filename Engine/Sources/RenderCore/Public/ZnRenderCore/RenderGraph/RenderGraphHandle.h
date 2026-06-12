#pragma once
#include <cstdint>

namespace zen
{
	/**
	* RenderGraph内の仮想リソースを指すハンドル。
	* indexはグラフ内のリソーススロット、versionは書き込みごとに増えるSSA的な世代番号。
	* 「どのパスの出力を読むか」をversionで区別することで、依存関係とカリングを正確に追跡する。
	*/
	template<typename Tag>
	struct TRenderGraphHandle final
	{
		static constexpr uint16_t InvalidIndex{ 0xFFFF };

		uint16_t index{ InvalidIndex };
		uint16_t version{ 0 };

		[[nodiscard]] constexpr bool IsValid() const noexcept { return index != InvalidIndex; }
		[[nodiscard]] constexpr bool operator==(const TRenderGraphHandle&) const noexcept = default;
	};

	using RGTextureHandle = TRenderGraphHandle<struct RGTextureTag>;
	using RGBufferHandle = TRenderGraphHandle<struct RGBufferTag>;
}
