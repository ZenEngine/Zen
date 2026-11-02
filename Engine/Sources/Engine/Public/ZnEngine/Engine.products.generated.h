// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Assets/Products/AnimBlendSpaceProduct.h>
#include <ZnEngine/Assets/Products/CurveProduct.h>
#include <ZnEngine/Assets/Products/EffectProduct.h>
#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnEngine/Assets/Products/InputMappingContextProduct.h>
#include <ZnEngine/Assets/Products/LevelProduct.h>
#include <ZnEngine/Assets/Products/MaterialParameterCollectionProduct.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/Products/PrefabProduct.h>
#include <ZnEngine/Assets/Products/ProjectSettingsProduct.h>
#include <ZnEngine/Assets/Products/ScriptDataProduct.h>
#include <ZnEngine/Assets/Products/SequenceProduct.h>
#include <ZnEngine/Assets/Products/SubsurfaceProfileProduct.h>
#include <ZnEngine/Assets/Products/UiLayoutProduct.h>

namespace zen
{
	template<> struct ProductTraits<::zen::AnimBlendSpaceSample> final
	{
		static constexpr uint32_t kVersion{ 0x4C9E0AAEu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x93959B62u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimBlendSpaceSample&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimBlendSpaceProduct> final
	{
		static constexpr uint32_t kVersion{ 0xDA0A77B0u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0x25D25FAFu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::AnimBlendSpaceProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.samples)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::CurveProductChannel> final
	{
		static constexpr uint32_t kVersion{ 0x505D2A2Eu };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x21A8B4A3u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CurveProductChannel&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CurveProductKey> final
	{
		static constexpr uint32_t kVersion{ 0x32CECB07u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x13F0AE97u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CurveProductKey&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CurveProduct> final
	{
		static constexpr uint32_t kVersion{ 0x9BD75F1Cu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xC3A64A08u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::CurveProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.channels)) { return false; }
			if (!verifier.CheckSpan(value.keys)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::EffectProductPart> final
	{
		static constexpr uint32_t kVersion{ 0x2C236120u };
		static constexpr uint32_t kSize{ 144u };
		static constexpr uint32_t kTypeKey{ 0x46CF8E63u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectProductPart&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectProductInput> final
	{
		static constexpr uint32_t kVersion{ 0x065FE2FDu };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0x70394266u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectProductInput&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectProductInputCopy> final
	{
		static constexpr uint32_t kVersion{ 0x6CA5E3FAu };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x7EAD97FBu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectProductInputCopy&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectProductRenderer> final
	{
		static constexpr uint32_t kVersion{ 0xA39DEA11u };
		static constexpr uint32_t kSize{ 88u };
		static constexpr uint32_t kTypeKey{ 0xD20B0631u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::EffectProductRenderer&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::EffectProduct> final
	{
		static constexpr uint32_t kVersion{ 0x27023AEFu };
		static constexpr uint32_t kSize{ 88u };
		static constexpr uint32_t kTypeKey{ 0x487417E2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::EffectProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.parts)) { return false; }
			if (!verifier.CheckSpan(value.inputs)) { return false; }
			if (!verifier.CheckSpan(value.bytes)) { return false; }
			if (!verifier.CheckSpan(value.inputInitial)) { return false; }
			if (!verifier.CheckSpan(value.inputCopies)) { return false; }
			if (!verifier.CheckSpan(value.renderers)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::GroomProductPoint> final
	{
		static constexpr uint32_t kVersion{ 0xE3FD91B4u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x423EF7B3u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::GroomProductPoint&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::GroomProductStrand> final
	{
		static constexpr uint32_t kVersion{ 0x39B5A197u };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x05A28013u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::GroomProductStrand&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::GroomProductCluster> final
	{
		static constexpr uint32_t kVersion{ 0x16CEF5D4u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0x0BE85DE3u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::GroomProductCluster&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::GroomProduct> final
	{
		static constexpr uint32_t kVersion{ 0x901C197Au };
		static constexpr uint32_t kSize{ 76u };
		static constexpr uint32_t kTypeKey{ 0x68017CEBu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::GroomProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.points0)) { return false; }
			if (!verifier.CheckSpan(value.points1)) { return false; }
			if (!verifier.CheckSpan(value.points2)) { return false; }
			if (!verifier.CheckSpan(value.strands)) { return false; }
			if (!verifier.CheckSpan(value.clusters)) { return false; }
			if (!verifier.CheckSpan(value.guides)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::InputProductAction> final
	{
		static constexpr uint32_t kVersion{ 0xCF68185Eu };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x298D4B6Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::InputProductAction& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::InputProductBinding> final
	{
		static constexpr uint32_t kVersion{ 0x7467A133u };
		static constexpr uint32_t kSize{ 44u };
		static constexpr uint32_t kTypeKey{ 0x95D1E41Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::InputProductBinding& value) noexcept
		{
			if (!verifier.CheckString(value.control)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::InputProductModifier> final
	{
		static constexpr uint32_t kVersion{ 0xD7EE0C38u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x529730CCu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::InputProductModifier&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::InputProductTrigger> final
	{
		static constexpr uint32_t kVersion{ 0x57A94206u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xD9C4B18Fu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::InputProductTrigger&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::InputMappingContextProduct> final
	{
		static constexpr uint32_t kVersion{ 0x8EAEAA2Au };
		static constexpr uint32_t kSize{ 44u };
		static constexpr uint32_t kTypeKey{ 0xE80DE35Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::InputMappingContextProduct& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			if (!verifier.CheckSpan(value.actions)) { return false; }
			for (const ::zen::InputProductAction& item : verifier.Elements(value.actions))
			{
				if (!ProductTraits<::zen::InputProductAction>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.bindings)) { return false; }
			for (const ::zen::InputProductBinding& item : verifier.Elements(value.bindings))
			{
				if (!ProductTraits<::zen::InputProductBinding>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.modifiers)) { return false; }
			if (!verifier.CheckSpan(value.triggers)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::LevelProduct> final
	{
		static constexpr uint32_t kVersion{ 0xE014520Eu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x1D9D101Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::LevelProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.entities)) { return false; }
			if (!verifier.CheckSpan(value.partition)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MaterialParameterCollectionEntry> final
	{
		static constexpr uint32_t kVersion{ 0x87444ED9u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x6053626Au }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MaterialParameterCollectionEntry& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MaterialParameterCollectionProduct> final
	{
		static constexpr uint32_t kVersion{ 0x1CFF6225u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x17838B41u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MaterialParameterCollectionProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.parameters)) { return false; }
			for (const ::zen::MaterialParameterCollectionEntry& item : verifier.Elements(value.parameters))
			{
				if (!ProductTraits<::zen::MaterialParameterCollectionEntry>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.defaults)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MaterialProductTexture> final
	{
		static constexpr uint32_t kVersion{ 0x6766EA1Eu };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0x937842D5u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MaterialProductTexture& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MaterialProductParameter> final
	{
		static constexpr uint32_t kVersion{ 0x02B6E31Au };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x9613F875u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MaterialProductParameter& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MaterialProductCollectionRef> final
	{
		static constexpr uint32_t kVersion{ 0xCC5CBE32u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0xD829C69Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MaterialProductCollectionRef& value) noexcept
		{
			if (!verifier.CheckString(value.parameterName)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::MaterialProductRtSource> final
	{
		static constexpr uint32_t kVersion{ 0xC4171053u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0xD1CBBD99u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MaterialProductRtSource&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MaterialProductValueOverride> final
	{
		static constexpr uint32_t kVersion{ 0xAD73116Fu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0x37943993u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MaterialProductValueOverride&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MaterialProductTextureOverride> final
	{
		static constexpr uint32_t kVersion{ 0x93888FE8u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x46D4540Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MaterialProductTextureOverride&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MaterialProduct> final
	{
		static constexpr uint32_t kVersion{ 0x580C0EA7u };
		static constexpr uint32_t kSize{ 152u };
		static constexpr uint32_t kTypeKey{ 0xA63551E2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MaterialProduct& value) noexcept
		{
			if (!verifier.CheckString(value.sourceHash)) { return false; }
			if (!verifier.CheckSpan(value.textures)) { return false; }
			for (const ::zen::MaterialProductTexture& item : verifier.Elements(value.textures))
			{
				if (!ProductTraits<::zen::MaterialProductTexture>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.parameters)) { return false; }
			for (const ::zen::MaterialProductParameter& item : verifier.Elements(value.parameters))
			{
				if (!ProductTraits<::zen::MaterialProductParameter>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.collections)) { return false; }
			for (const ::zen::MaterialProductCollectionRef& item : verifier.Elements(value.collections))
			{
				if (!ProductTraits<::zen::MaterialProductCollectionRef>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.rtSources)) { return false; }
			if (!verifier.CheckSpan(value.valueOverrides)) { return false; }
			if (!verifier.CheckSpan(value.textureOverrides)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::PrefabProduct> final
	{
		static constexpr uint32_t kVersion{ 0x07AE1C50u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x8A324C5Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::PrefabProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.entities)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ProjectSettingsCollisionChannel> final
	{
		static constexpr uint32_t kVersion{ 0xF356DACDu };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xFB508DBDu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ProjectSettingsCollisionChannel& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ProjectSettingsCollisionPreset> final
	{
		static constexpr uint32_t kVersion{ 0x9EC02E57u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x90D93EA1u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ProjectSettingsCollisionPreset& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ProjectSettingsProduct> final
	{
		static constexpr uint32_t kVersion{ 0xCFC12DDFu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0xB6ABBAB9u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ProjectSettingsProduct& value) noexcept
		{
			if (!verifier.CheckString(value.defaultGameRules)) { return false; }
			if (!verifier.CheckSpan(value.collisionChannels)) { return false; }
			for (const ::zen::ProjectSettingsCollisionChannel& item : verifier.Elements(value.collisionChannels))
			{
				if (!ProductTraits<::zen::ProjectSettingsCollisionChannel>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.collisionPresets)) { return false; }
			for (const ::zen::ProjectSettingsCollisionPreset& item : verifier.Elements(value.collisionPresets))
			{
				if (!ProductTraits<::zen::ProjectSettingsCollisionPreset>::VerifyReferences(verifier, item)) { return false; }
			}
			return true;
		}
	};
	template<> struct ProductTraits<::zen::ScriptDataProduct> final
	{
		static constexpr uint32_t kVersion{ 0xA6543CC5u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xB03484BCu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::ScriptDataProduct& value) noexcept
		{
			if (!verifier.CheckString(value.typeName)) { return false; }
			if (!verifier.CheckSpan(value.values)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SequenceProductBinding> final
	{
		static constexpr uint32_t kVersion{ 0x09D02467u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0x55C6149Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SequenceProductBinding& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SequenceProductCameraCut> final
	{
		static constexpr uint32_t kVersion{ 0xF02530A4u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x414C7603u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductCameraCut&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProductTransformTrack> final
	{
		static constexpr uint32_t kVersion{ 0x2F8868C4u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0x54ADF50Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductTransformTrack&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProductPropertyTrack> final
	{
		static constexpr uint32_t kVersion{ 0x89AA99D0u };
		static constexpr uint32_t kSize{ 32u };
		static constexpr uint32_t kTypeKey{ 0x6FA317B2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SequenceProductPropertyTrack& value) noexcept
		{
			if (!verifier.CheckString(value.path)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SequenceProductAnimClipSection> final
	{
		static constexpr uint32_t kVersion{ 0xF21743F1u };
		static constexpr uint32_t kSize{ 48u };
		static constexpr uint32_t kTypeKey{ 0xD4CB62D8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductAnimClipSection&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProductEvent> final
	{
		static constexpr uint32_t kVersion{ 0xE79F5284u };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x70E5AFF2u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SequenceProductEvent& value) noexcept
		{
			if (!verifier.CheckString(value.name)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SequenceProductVisibilitySection> final
	{
		static constexpr uint32_t kVersion{ 0xC993F3DEu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0x1B396959u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductVisibilitySection&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProductCurve> final
	{
		static constexpr uint32_t kVersion{ 0x3C03CBC0u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x72332EA9u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductCurve&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProductKey> final
	{
		static constexpr uint32_t kVersion{ 0x539E81BDu };
		static constexpr uint32_t kSize{ 24u };
		static constexpr uint32_t kTypeKey{ 0xAE45C63Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductKey&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProductWriteTarget> final
	{
		static constexpr uint32_t kVersion{ 0x0612200Du };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xC2611EF4u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SequenceProductWriteTarget&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SequenceProduct> final
	{
		static constexpr uint32_t kVersion{ 0xDF06B784u };
		static constexpr uint32_t kSize{ 96u };
		static constexpr uint32_t kTypeKey{ 0xB1997A86u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SequenceProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.bindings)) { return false; }
			for (const ::zen::SequenceProductBinding& item : verifier.Elements(value.bindings))
			{
				if (!ProductTraits<::zen::SequenceProductBinding>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.cameraCuts)) { return false; }
			if (!verifier.CheckSpan(value.transformTracks)) { return false; }
			if (!verifier.CheckSpan(value.propertyTracks)) { return false; }
			for (const ::zen::SequenceProductPropertyTrack& item : verifier.Elements(value.propertyTracks))
			{
				if (!ProductTraits<::zen::SequenceProductPropertyTrack>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.animClipSections)) { return false; }
			if (!verifier.CheckSpan(value.events)) { return false; }
			for (const ::zen::SequenceProductEvent& item : verifier.Elements(value.events))
			{
				if (!ProductTraits<::zen::SequenceProductEvent>::VerifyReferences(verifier, item)) { return false; }
			}
			if (!verifier.CheckSpan(value.visibilitySections)) { return false; }
			if (!verifier.CheckSpan(value.curves)) { return false; }
			if (!verifier.CheckSpan(value.keys)) { return false; }
			if (!verifier.CheckSpan(value.writeTargets)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SubsurfaceProfileProduct> final
	{
		static constexpr uint32_t kVersion{ 0x62569DDCu };
		static constexpr uint32_t kSize{ 68u };
		static constexpr uint32_t kTypeKey{ 0x60B1128Fu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SubsurfaceProfileProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::UiLayoutProduct> final
	{
		static constexpr uint32_t kVersion{ 0x108C2B41u };
		static constexpr uint32_t kSize{ 8u };
		static constexpr uint32_t kTypeKey{ 0xD16A9B2Du }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::UiLayoutProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.markup)) { return false; }
			return true;
		}
	};
}
