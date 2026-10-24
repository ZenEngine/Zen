// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnTerrainCook/TerrainProduct.h>

namespace zen
{
	template<> struct ProductTraits<::zen::TerrainLayerRecord> final
	{
		static constexpr uint32_t kVersion{ 0x81E42985u };
		static constexpr uint32_t kSize{ 80u };
		static constexpr uint32_t kTypeKey{ 0xB933F8FDu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TerrainLayerRecord&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TerrainNodeRecord> final
	{
		static constexpr uint32_t kVersion{ 0x5FD7EC7Du };
		static constexpr uint32_t kSize{ 96u };
		static constexpr uint32_t kTypeKey{ 0x5D66D34Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TerrainNodeRecord&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TerrainProduct> final
	{
		static constexpr uint32_t kVersion{ 0xAC52150Du };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0x06B66CD6u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.nodes)) { return false; }
			if (!verifier.CheckSpan(value.layers)) { return false; }
			return true;
		}
	};
}
