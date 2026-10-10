// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnTextureCook/TextureProduct.h>

namespace zen
{
	template<> struct ProductTraits<::zen::TextureCubeProduct> final
	{
		static constexpr uint32_t kVersion{ 0xE1CDBED7u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xED3C1E4Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TextureCubeProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TextureProduct> final
	{
		static constexpr uint32_t kVersion{ 0x858346ACu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x640CB548u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TextureProduct&) noexcept { return true; }
	};
}
