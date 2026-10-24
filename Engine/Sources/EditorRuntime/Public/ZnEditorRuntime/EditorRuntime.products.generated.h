// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>

namespace zen
{
	template<> struct ProductTraits<::zen::AnimPreviewJoint> final
	{
		static constexpr uint32_t kVersion{ 0x8731BCB4u };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0xBF61506Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimPreviewJoint&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimPreviewMarker> final
	{
		static constexpr uint32_t kVersion{ 0x844EA441u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x0B69EB5Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimPreviewMarker&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimPreviewDocumentMsg> final
	{
		static constexpr uint32_t kVersion{ 0x559D2694u };
		static constexpr uint32_t kSize{ 104u };
		static constexpr uint32_t kTypeKey{ 0xF7B50A71u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::AnimPreviewDocumentMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.joints)) { return false; }
			if (!verifier.CheckString(value.jointNames)) { return false; }
			if (!verifier.CheckSpan(value.missingTrackHashes)) { return false; }
			if (!verifier.CheckSpan(value.markers)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::AnimPreviewJointPickedMsg> final
	{
		static constexpr uint32_t kVersion{ 0xFDFE9455u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xA76AAE68u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimPreviewJointPickedMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimPreviewTimeMsg> final
	{
		static constexpr uint32_t kVersion{ 0x5E9B1F0Bu };
		static constexpr uint32_t kSize{ 88u };
		static constexpr uint32_t kTypeKey{ 0xF8274161u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimPreviewTimeMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AssetThumbnailReadyMsg> final
	{
		static constexpr uint32_t kVersion{ 0xA4F073F0u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0xF927E066u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::AssetThumbnailReadyMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.rgba)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::CameraSpeedChangedMsg> final
	{
		static constexpr uint32_t kVersion{ 0xBD306617u };
		static constexpr uint32_t kSize{ 1u };
		static constexpr uint32_t kTypeKey{ 0xB5EBD9FDu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CameraSpeedChangedMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CaptureViewportMsg> final
	{
		static constexpr uint32_t kVersion{ 0x07006FB2u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0xCF98305Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CaptureViewportMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CloseMeshPreviewMsg> final
	{
		static constexpr uint32_t kVersion{ 0x0936AB52u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xAAC6CCEAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CloseMeshPreviewMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CloseSceneViewportMsg> final
	{
		static constexpr uint32_t kVersion{ 0xB19D0AE1u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x2F3AA22Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CloseSceneViewportMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::ComponentFieldsChangedMsg> final
	{
		static constexpr uint32_t kVersion{ 0x4A9055BFu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x0C334FC9u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ComponentFieldsChangedMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.fields)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ConsoleCatalogEntry> final
	{
		static constexpr uint32_t kVersion{ 0xF6153393u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0xB00D64DAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ConsoleCatalogEntry& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			if (!verifier.CheckString(value.help)) { return false; }
			if (!verifier.CheckString(value.value)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ConsoleCatalogMsg> final
	{
		static constexpr uint32_t kVersion{ 0xEA069D84u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xA8BA1927u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ConsoleCatalogMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.entries)) { return false; }
			for (const ::zen::ConsoleCatalogEntry& item : verifier.Elements(value.entries))
			{
				if (!ProductTraits<::zen::ConsoleCatalogEntry>::VerifyReferences(verifier, item)) { return false; }
			}
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ConsoleCommandMsg> final
	{
		static constexpr uint32_t kVersion{ 0x2EA7B589u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x6FA78985u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ConsoleCommandMsg& value) noexcept
		{
			if (!verifier.CheckString(value.commandLine)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ConsoleCommandResultMsg> final
	{
		static constexpr uint32_t kVersion{ 0x3B7B9BB0u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x7F10F972u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ConsoleCommandResultMsg& value) noexcept
		{
			if (!verifier.CheckString(value.text)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::EditorCommandMsg> final
	{
		static constexpr uint32_t kVersion{ 0x2255CEDAu };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xF8C84D3Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::EditorCommandMsg& value) noexcept
		{
			if (!verifier.CheckString(value.commandId)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::EffectPreviewChannelStats> final
	{
		static constexpr uint32_t kVersion{ 0x951BD1C9u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x9BDEA087u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectPreviewChannelStats&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectPreviewPartStats> final
	{
		static constexpr uint32_t kVersion{ 0x2AA5A812u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0x06E6B987u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectPreviewPartStats&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectPreviewSnapshotPart> final
	{
		static constexpr uint32_t kVersion{ 0x6A3C69CBu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x805B87E4u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectPreviewSnapshotPart&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectPreviewSnapshotMsg> final
	{
		static constexpr uint32_t kVersion{ 0x80512444u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0x04C53F32u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::EffectPreviewSnapshotMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.parts)) { return false; }
			if (!verifier.CheckSpan(value.slots)) { return false; }
			if (!verifier.CheckSpan(value.bytes)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::EffectPreviewStatsMsg> final
	{
		static constexpr uint32_t kVersion{ 0x68E71C5Cu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x25978D0Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::EffectPreviewStatsMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.parts)) { return false; }
			if (!verifier.CheckSpan(value.channels)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::FoliageBrushMsg> final
	{
		static constexpr uint32_t kVersion{ 0xBF598656u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xF522E1D8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::FoliageBrushMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.data)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::GizmoStateChangedMsg> final
	{
		static constexpr uint32_t kVersion{ 0xD2D8C77Au };
		static constexpr uint32_t kSize{ 2u };
		static constexpr uint32_t kTypeKey{ 0x7F739D20u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::GizmoStateChangedMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::LogMsg> final
	{
		static constexpr uint32_t kVersion{ 0x1BCCDA23u };
		static constexpr uint32_t kSize{ 20u };
		static constexpr uint32_t kTypeKey{ 0x9CFF0815u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::LogMsg& value) noexcept
		{
			if (!verifier.CheckString(value.category)) { return false; }
			if (!verifier.CheckString(value.message)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MeshPreviewCollisionMsg> final
	{
		static constexpr uint32_t kVersion{ 0x6394141Bu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x888D8384u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MeshPreviewCollisionMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.hullPointCounts)) { return false; }
			if (!verifier.CheckSpan(value.hullIndexCounts)) { return false; }
			if (!verifier.CheckSpan(value.pointsXyz)) { return false; }
			if (!verifier.CheckSpan(value.indices)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MeshPreviewReadyMsg> final
	{
		static constexpr uint32_t kVersion{ 0xF294906Cu };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x07B91D01u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MeshPreviewReadyMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::NotificationMsg> final
	{
		static constexpr uint32_t kVersion{ 0x9D2E11E7u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0x6E59E0BAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::NotificationMsg& value) noexcept
		{
			if (!verifier.CheckString(value.message)) { return false; }
			if (!verifier.CheckString(value.linkLabel)) { return false; }
			if (!verifier.CheckString(value.linkPath)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::OpenMeshPreviewMsg> final
	{
		static constexpr uint32_t kVersion{ 0x194F3D16u };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0xFB66551Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::OpenMeshPreviewMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::OpenSceneViewportMsg> final
	{
		static constexpr uint32_t kVersion{ 0xB76371E5u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xE4B05B71u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::OpenSceneViewportMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PickResultMsg> final
	{
		static constexpr uint32_t kVersion{ 0xC463ACA6u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xF901543Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PickResultMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementPreviewBeginMsg> final
	{
		static constexpr uint32_t kVersion{ 0xC151A6C0u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xFEC04A25u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacementPreviewBeginMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementPreviewEndMsg> final
	{
		static constexpr uint32_t kVersion{ 0x09C599B1u };
		static constexpr uint32_t kSize{ 1u };
		static constexpr uint32_t kTypeKey{ 0xE7C712B9u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacementPreviewEndMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementPreviewMoveMsg> final
	{
		static constexpr uint32_t kVersion{ 0x03528B02u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x812CDA57u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacementPreviewMoveMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlacementPreviewTransformMsg> final
	{
		static constexpr uint32_t kVersion{ 0x56BB63E4u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x62FFD9AAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlacementPreviewTransformMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::PlayStateMsg> final
	{
		static constexpr uint32_t kVersion{ 0xB782B633u };
		static constexpr uint32_t kSize{ 3u };
		static constexpr uint32_t kTypeKey{ 0xC4DA14EAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::PlayStateMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::RenderAssetThumbnailMsg> final
	{
		static constexpr uint32_t kVersion{ 0x763ABCC8u };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0xABDC8373u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::RenderAssetThumbnailMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::RuntimeOperationMsg> final
	{
		static constexpr uint32_t kVersion{ 0x0948C750u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xA904E084u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::RuntimeOperationMsg& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			if (!verifier.CheckString(value.paramsJson)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::RuntimeOperationResultMsg> final
	{
		static constexpr uint32_t kVersion{ 0x98EB3377u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x4C2659AFu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::RuntimeOperationResultMsg& value) noexcept
		{
			if (!verifier.CheckString(value.resultJson)) { return false; }
			if (!verifier.CheckString(value.error)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneAttachComponentMsg> final
	{
		static constexpr uint32_t kVersion{ 0x07C43644u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x00D9547Fu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneAttachComponentMsg& value) noexcept
		{
			if (!verifier.CheckString(value.componentTypeName)) { return false; }
			if (!verifier.CheckSpan(value.fields)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneBeginLoadMsg> final
	{
		static constexpr uint32_t kVersion{ 0xC1053632u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x31E0C93Cu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneBeginLoadMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SceneCollisionChannelEntry> final
	{
		static constexpr uint32_t kVersion{ 0x1FAAE60Fu };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x59517E3Fu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneCollisionChannelEntry& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneCollisionPresetEntry> final
	{
		static constexpr uint32_t kVersion{ 0xE4305F19u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x51C4C5D3u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneCollisionPresetEntry& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneDestroyMsg> final
	{
		static constexpr uint32_t kVersion{ 0x1C913C52u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xAD89C859u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneDestroyMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SceneDetachComponentMsg> final
	{
		static constexpr uint32_t kVersion{ 0xF1A30E4Cu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xC7E72385u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneDetachComponentMsg& value) noexcept
		{
			if (!verifier.CheckString(value.componentTypeName)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneEndLoadMsg> final
	{
		static constexpr uint32_t kVersion{ 0x9B95442Cu };
		static constexpr uint32_t kSize{ 1u };
		static constexpr uint32_t kTypeKey{ 0x0F7529E4u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneEndLoadMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SceneEntityReadyMsg> final
	{
		static constexpr uint32_t kVersion{ 0x5642E056u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x259ADEEDu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneEntityReadyMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SceneGameSettingsMsg> final
	{
		static constexpr uint32_t kVersion{ 0xEDBD162Bu };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0xD18648D6u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneGameSettingsMsg& value) noexcept
		{
			if (!verifier.CheckString(value.projectDefaultRules)) { return false; }
			if (!verifier.CheckSpan(value.collisionChannels)) { return false; }
			for (const ::zen::SceneCollisionChannelEntry& item : verifier.Elements(value.collisionChannels))
			{
				if (!ProductTraits<::zen::SceneCollisionChannelEntry>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.collisionPresets)) { return false; }
			for (const ::zen::SceneCollisionPresetEntry& item : verifier.Elements(value.collisionPresets))
			{
				if (!ProductTraits<::zen::SceneCollisionPresetEntry>::VerifyReferences(verifier, item)) { return false; }
			}
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneRegisterAssetPathMsg> final
	{
		static constexpr uint32_t kVersion{ 0x6BF8B222u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x5B2CF6D7u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneRegisterAssetPathMsg& value) noexcept
		{
			if (!verifier.CheckString(value.absolutePath)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneRenameMsg> final
	{
		static constexpr uint32_t kVersion{ 0x8DE2989Bu };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xE0F9F641u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneRenameMsg& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneReparentMsg> final
	{
		static constexpr uint32_t kVersion{ 0xCEA39248u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xEA7CFA14u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneReparentMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SceneSetVisibilityMsg> final
	{
		static constexpr uint32_t kVersion{ 0xD83FDB8Au };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x29D00D6Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneSetVisibilityMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SceneSpawnMsg> final
	{
		static constexpr uint32_t kVersion{ 0x641986D1u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x808A0212u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SceneSpawnMsg& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SceneViewportReadyMsg> final
	{
		static constexpr uint32_t kVersion{ 0x7808B923u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x7706E100u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SceneViewportReadyMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SetAnimPreviewContextMsg> final
	{
		static constexpr uint32_t kVersion{ 0x0CB42E48u };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0xB78F7C79u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SetAnimPreviewContextMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SetAnimPreviewStateMsg> final
	{
		static constexpr uint32_t kVersion{ 0x969C97A5u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x939C7C87u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SetAnimPreviewStateMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SetEffectPreviewStateMsg> final
	{
		static constexpr uint32_t kVersion{ 0xCFD36056u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x30F1EDF3u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SetEffectPreviewStateMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.hiddenParts)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SetGizmoStateMsg> final
	{
		static constexpr uint32_t kVersion{ 0xEAFF63A8u };
		static constexpr uint32_t kSize{ 2u };
		static constexpr uint32_t kTypeKey{ 0x77137616u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SetGizmoStateMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SetSceneViewportSettingsMsg> final
	{
		static constexpr uint32_t kVersion{ 0xD70B05ACu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xF36D3EC2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SetSceneViewportSettingsMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SetSelectionMsg> final
	{
		static constexpr uint32_t kVersion{ 0x9D79E948u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x2C84C649u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SetSelectionMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.entityIds)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SetUiLayoutPreviewStateMsg> final
	{
		static constexpr uint32_t kVersion{ 0x702E58C3u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x3BA9C530u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SetUiLayoutPreviewStateMsg& value) noexcept
		{
			if (!verifier.CheckString(value.markup)) { return false; }
			if (!verifier.CheckString(value.selectedPath)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TargetHelloMsg> final
	{
		static constexpr uint32_t kVersion{ 0xCC0CF747u };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x40D79C5Au }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TargetHelloMsg& value) noexcept
		{
			if (!verifier.CheckString(value.runtimeInstanceId)) { return false; }
			if (!verifier.CheckString(value.launchId)) { return false; }
			if (!verifier.CheckString(value.instanceName)) { return false; }
			if (!verifier.CheckString(value.projectDir)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TerrainBrushMaskMsg> final
	{
		static constexpr uint32_t kVersion{ 0x5355C443u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xAE739F3Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainBrushMaskMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.data)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TerrainBrushStampsMsg> final
	{
		static constexpr uint32_t kVersion{ 0x216D4D5Cu };
		static constexpr uint32_t kSize{ 64u };
		static constexpr uint32_t kTypeKey{ 0x6769F9D2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainBrushStampsMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.stamps)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TerrainBrushToolMsg> final
	{
		static constexpr uint32_t kVersion{ 0xB27C9639u };
		static constexpr uint32_t kSize{ 72u };
		static constexpr uint32_t kTypeKey{ 0x435B33D0u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TerrainBrushToolMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TerrainEditBaseAdjustMsg> final
	{
		static constexpr uint32_t kVersion{ 0x15309A1Eu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xF33E814Au }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainEditBaseAdjustMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.offsets)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TerrainEditSectorDeltaMsg> final
	{
		static constexpr uint32_t kVersion{ 0x1A2A0D7Bu };
		static constexpr uint32_t kSize{ 72u };
		static constexpr uint32_t kTypeKey{ 0x99F51B16u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainEditSectorDeltaMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.delta)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TerrainEditSessionBeganMsg> final
	{
		static constexpr uint32_t kVersion{ 0xD47AF69Au };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0x417D3923u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TerrainEditSessionBeganMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TerrainEditUploadDeltaMsg> final
	{
		static constexpr uint32_t kVersion{ 0xFA2EE480u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0xCB1815E9u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainEditUploadDeltaMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.delta)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TerrainErosionBakeMsg> final
	{
		static constexpr uint32_t kVersion{ 0xF38DFC53u };
		static constexpr uint32_t kSize{ 72u };
		static constexpr uint32_t kTypeKey{ 0xD363EA4Au }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TerrainErosionBakeMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TerrainErosionStatusMsg> final
	{
		static constexpr uint32_t kVersion{ 0x700078FBu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x77B18B27u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TerrainErosionStatusMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::TerrainWorldDataUploadMsg> final
	{
		static constexpr uint32_t kVersion{ 0x74758A13u };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x334B34E5u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::TerrainWorldDataUploadMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.data)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::TransformChangedMsg> final
	{
		static constexpr uint32_t kVersion{ 0x32F465ECu };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0xCAB8F4EFu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::TransformChangedMsg&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::UiLayoutPreviewEventMsg> final
	{
		static constexpr uint32_t kVersion{ 0x3F0CFA1Du };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xC6FF86D3u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::UiLayoutPreviewEventMsg& value) noexcept
		{
			if (!verifier.CheckString(value.text)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ViewportCaptureReadyMsg> final
	{
		static constexpr uint32_t kVersion{ 0xDF11556Fu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0xB78BC91Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ViewportCaptureReadyMsg& value) noexcept
		{
			if (!verifier.CheckSpan(value.png)) { return false; }
			if (!verifier.CheckString(value.error)) { return false; }
			return true;
		}
	};
}
