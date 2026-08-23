// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>

namespace zen
{
	template<> struct ProductTraits<::zen::MaterialProduct> final
	{
		static constexpr uint32_t kVersion{ 0x62E39AE7u };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0xA63551E2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::MaterialProductParameter> final
	{
		static constexpr uint32_t kVersion{ 0x02B6E31Au };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x9613F875u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::MaterialProductTexture> final
	{
		static constexpr uint32_t kVersion{ 0x1F6E7DCFu };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0x937842D5u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::PrefabProduct> final
	{
		static constexpr uint32_t kVersion{ 0x07AE1C50u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x8A324C5Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::UiLayoutProduct> final
	{
		static constexpr uint32_t kVersion{ 0x108C2B41u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xD16A9B2Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
}
