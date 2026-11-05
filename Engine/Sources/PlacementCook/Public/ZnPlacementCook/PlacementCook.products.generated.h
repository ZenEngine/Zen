// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnPlacementCook/PlacementProduct.h>

namespace zen
{
	template<> struct ProductTraits<::zen::PlacedInstanceExactProduct> final
	{
		static constexpr uint32_t kVersion{ 0x4B08C43Fu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0xCA697726u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacedInstanceExactProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacedInstanceIdProduct> final
	{
		static constexpr uint32_t kVersion{ 0xE32D954Du };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x8E6BF8E8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacedInstanceIdProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacedInstanceProduct> final
	{
		static constexpr uint32_t kVersion{ 0x18E2DA6Eu };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x00D3F9ABu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacedInstanceProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementTypeRecord> final
	{
		static constexpr uint32_t kVersion{ 0x9CDA9EDAu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x462F62B8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacementTypeRecord&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementSectorRecord> final
	{
		static constexpr uint32_t kVersion{ 0xAF13BBF6u };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0x760CCDD2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacementSectorRecord&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementProduct> final
	{
		static constexpr uint32_t kVersion{ 0xEE88CF44u };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0x79AC2A10u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::PlacementProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.types)) { return false; }
			if (!verifier.CheckSpan(value.sectors)) { return false; }
			return true;
		}
	};
}
