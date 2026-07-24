// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>

namespace zen
{
	template<> struct ProductTraits<::zen::CloseMeshPreviewMsg> final
	{
		static constexpr uint32_t kVersion{ 0x0936AB52u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xAAC6CCEAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::ConsoleCatalogEntry> final
	{
		static constexpr uint32_t kVersion{ 0xF6153393u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0xB00D64DAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::ConsoleCatalogMsg> final
	{
		static constexpr uint32_t kVersion{ 0x65D910C0u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xA8BA1927u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::ConsoleCommandMsg> final
	{
		static constexpr uint32_t kVersion{ 0xC20AC0A9u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x6FA78985u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::EditorCommandMsg> final
	{
		static constexpr uint32_t kVersion{ 0x2255CEDAu };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xF8C84D3Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::LogMsg> final
	{
		static constexpr uint32_t kVersion{ 0x1BCCDA23u };
		static constexpr uint32_t kSize{ 20u };
		static constexpr uint32_t kTypeKey{ 0x9CFF0815u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::MeshPreviewCollisionMsg> final
	{
		static constexpr uint32_t kVersion{ 0x6394141Bu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x888D8384u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::MeshPreviewReadyMsg> final
	{
		static constexpr uint32_t kVersion{ 0xF294906Cu };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x07B91D01u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::NotificationMsg> final
	{
		static constexpr uint32_t kVersion{ 0x9D2E11E7u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0x6E59E0BAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::OpenMeshPreviewMsg> final
	{
		static constexpr uint32_t kVersion{ 0xF799DA6Au };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0xFB66551Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::PickResultMsg> final
	{
		static constexpr uint32_t kVersion{ 0xC463ACA6u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xF901543Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneAttachComponentMsg> final
	{
		static constexpr uint32_t kVersion{ 0xDFEFE472u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x00D9547Fu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneBeginLoadMsg> final
	{
		static constexpr uint32_t kVersion{ 0xC1053632u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x31E0C93Cu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneDestroyMsg> final
	{
		static constexpr uint32_t kVersion{ 0x1C913C52u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xAD89C859u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneDetachComponentMsg> final
	{
		static constexpr uint32_t kVersion{ 0x2952EAE4u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xC7E72385u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneEndLoadMsg> final
	{
		static constexpr uint32_t kVersion{ 0x9B95442Cu };
		static constexpr uint32_t kSize{ 1u };
		static constexpr uint32_t kTypeKey{ 0x0F7529E4u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneRegisterAssetPathMsg> final
	{
		static constexpr uint32_t kVersion{ 0x6BF8B222u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x5B2CF6D7u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneRenameMsg> final
	{
		static constexpr uint32_t kVersion{ 0x8DE2989Bu };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xE0F9F641u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneReparentMsg> final
	{
		static constexpr uint32_t kVersion{ 0xCEA39248u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xEA7CFA14u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SceneSpawnMsg> final
	{
		static constexpr uint32_t kVersion{ 0x0B86772Du };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x808A0212u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::SetSelectionMsg> final
	{
		static constexpr uint32_t kVersion{ 0x9D79E948u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x2C84C649u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
	template<> struct ProductTraits<::zen::TransformChangedMsg> final
	{
		static constexpr uint32_t kVersion{ 0x72265752u };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0xCAB8F4EFu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
	};
}
