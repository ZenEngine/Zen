// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnMeshCook/RenderMesh.h>

namespace zen
{
	template<> struct ProductTraits<::zen::AnimClipMarker> final
	{
		static constexpr uint32_t kVersion{ 0xFEBAEC51u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x5153DE6Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimClipMarker&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimRootMotionKey> final
	{
		static constexpr uint32_t kVersion{ 0x44110695u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0x46516BA8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimRootMotionKey&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimClipProduct> final
	{
		static constexpr uint32_t kVersion{ 0x51EB1C5Eu };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0xAF6C0BD8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::AnimClipProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.jointPathHashes)) { return false; }
			if (!verifier.CheckSpan(value.rootMotion)) { return false; }
			if (!verifier.CheckSpan(value.markers)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::CollisionHullPoint> final
	{
		static constexpr uint32_t kVersion{ 0x7E62505Au };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xB55B5689u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CollisionHullPoint&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CollisionHullRange> final
	{
		static constexpr uint32_t kVersion{ 0x557473D9u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xC0BCC1EAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CollisionHullRange&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::StaticMeshSubMesh> final
	{
		static constexpr uint32_t kVersion{ 0x08971346u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x9A0B9000u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::StaticMeshSubMesh&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::StaticMeshMeshletLod> final
	{
		static constexpr uint32_t kVersion{ 0x402661C2u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xE4386948u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::StaticMeshMeshletLod&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MeshStreamingPage> final
	{
		static constexpr uint32_t kVersion{ 0x9D1F674Au };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0xD04756DAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MeshStreamingPage&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MeshStreamingRootLayout> final
	{
		static constexpr uint32_t kVersion{ 0x80D4726Fu };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0xDF0F7A7Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MeshStreamingRootLayout&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MeshProduct> final
	{
		static constexpr uint32_t kVersion{ 0x2AD64753u };
		static constexpr uint32_t kSize{ 304u };
		static constexpr uint32_t kTypeKey{ 0xAC4B5A4Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MeshProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.subMeshes)) { return false; }
			if (!verifier.CheckSpan(value.meshletLods)) { return false; }
			if (!verifier.CheckSpan(value.defaultMaterials)) { return false; }
			if (!verifier.CheckSpan(value.collisionHulls)) { return false; }
			if (!verifier.CheckSpan(value.collisionHullIndices)) { return false; }
			if (!verifier.CheckSpan(value.subMeshUvDensity)) { return false; }
			if (!verifier.CheckSpan(value.streamingPages)) { return false; }
			if (!verifier.CheckSpan(value.streamingDependencies)) { return false; }
			if (!verifier.CheckSpan(value.streamingFallbackRanges)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SkeletonJointProduct> final
	{
		static constexpr uint32_t kVersion{ 0x0F5E1A99u };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0x9820D176u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SkeletonJointProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SkeletonProduct> final
	{
		static constexpr uint32_t kVersion{ 0x18DD0D5Eu };
		static constexpr uint32_t kSize{ 20u };
		static constexpr uint32_t kTypeKey{ 0x6A9B557Cu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SkeletonProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.joints)) { return false; }
			if (!verifier.CheckString(value.jointNames)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SkinnedMeshLodProduct> final
	{
		static constexpr uint32_t kVersion{ 0x16168B4Fu };
		static constexpr uint32_t kSize{ 80u };
		static constexpr uint32_t kTypeKey{ 0xD793D2D1u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SkinnedMeshLodProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SkinnedMeshProduct> final
	{
		static constexpr uint32_t kVersion{ 0xABEC04EAu };
		static constexpr uint32_t kSize{ 232u };
		static constexpr uint32_t kTypeKey{ 0x2E31F6FEu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::SkinnedMeshProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.subMeshes)) { return false; }
			if (!verifier.CheckSpan(value.meshletLods)) { return false; }
			if (!verifier.CheckSpan(value.skinJointPathHashes)) { return false; }
			if (!verifier.CheckSpan(value.inverseBind)) { return false; }
			if (!verifier.CheckSpan(value.jointBounds)) { return false; }
			if (!verifier.CheckSpan(value.defaultMaterials)) { return false; }
			if (!verifier.CheckSpan(value.lods)) { return false; }
			if (!verifier.CheckSpan(value.lodSkinJointPathHashes)) { return false; }
			if (!verifier.CheckSpan(value.lodInverseBind)) { return false; }
			if (!verifier.CheckSpan(value.lodJointBounds)) { return false; }
			if (!verifier.CheckSpan(value.lodSubMeshes)) { return false; }
			if (!verifier.CheckSpan(value.lodMeshletLods)) { return false; }
			return true;
		}
	};
}
