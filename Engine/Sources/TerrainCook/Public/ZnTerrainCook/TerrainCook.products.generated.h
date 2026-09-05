// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnTerrainCook/TerrainProduct.h>

namespace zen
{
	template<> struct ProductTraits<::zen::TerrainLayerRecord> final
	{
		static constexpr uint32_t kVersion{ 0x77FC4CECu };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0xB933F8FDu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::TerrainNodeRecord> final
	{
		static constexpr uint32_t kVersion{ 0x21E219B4u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x5D66D34Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::TerrainProduct> final
	{
		static constexpr uint32_t kVersion{ 0xFB041044u };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0x06B66CD6u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
}
