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
		static constexpr uint32_t kVersion{ 0x34675F05u };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0x5153DE6Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimClipMarker&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimRootMotionKey> final
	{
		static constexpr uint32_t kVersion{ 0x6AC06C57u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0x46516BA8u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::AnimRootMotionKey&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::AnimClipProduct> final
	{
		static constexpr uint32_t kVersion{ 0xD79CC14Bu };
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
		static constexpr uint32_t kVersion{ 0x060F5AB0u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xB55B5689u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CollisionHullPoint&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::CollisionHullRange> final
	{
		static constexpr uint32_t kVersion{ 0xDC2CE30Fu };
		static constexpr uint32_t kSize{ 16u };
		static constexpr uint32_t kTypeKey{ 0xC0BCC1EAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::CollisionHullRange&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::StaticMeshSubMesh> final
	{
		static constexpr uint32_t kVersion{ 0x9FE0B4E0u };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0x9A0B9000u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::StaticMeshSubMesh&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::StaticMeshMeshletLod> final
	{
		static constexpr uint32_t kVersion{ 0xBB18C3CEu };
		static constexpr uint32_t kSize{ 12u };
		static constexpr uint32_t kTypeKey{ 0xE4386948u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::StaticMeshMeshletLod&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MeshStreamingPage> final
	{
		static constexpr uint32_t kVersion{ 0x5F3426BCu };
		static constexpr uint32_t kSize{ 40u };
		static constexpr uint32_t kTypeKey{ 0xD04756DAu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MeshStreamingPage&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MeshStreamingRootLayout> final
	{
		static constexpr uint32_t kVersion{ 0x1849E8E5u };
		static constexpr uint32_t kSize{ 28u };
		static constexpr uint32_t kTypeKey{ 0xDF0F7A7Bu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::MeshStreamingRootLayout&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::MeshProduct> final
	{
		static constexpr uint32_t kVersion{ 0x2D7C1AD4u };
		static constexpr uint32_t kSize{ 320u };
		static constexpr uint32_t kTypeKey{ 0xAC4B5A4Eu }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier& verifier, const ::zen::MeshProduct& value) noexcept
		{
			if (!verifier.CheckSpan(value.subMeshes)) { return false; }
			if (!verifier.CheckSpan(value.meshletLods)) { return false; }
			if (!verifier.CheckSpan(value.defaultMaterials)) { return false; }
			if (!verifier.CheckSpan(value.collisionHulls)) { return false; }
			if (!verifier.CheckSpan(value.collisionHullIndices)) { return false; }
			if (!verifier.CheckSpan(value.subMeshUvDensity)) { return false; }
			if (!verifier.CheckSpan(value.subMeshUv1Density)) { return false; }
			if (!verifier.CheckSpan(value.subMeshBounds)) { return false; }
			if (!verifier.CheckSpan(value.streamingPages)) { return false; }
			if (!verifier.CheckSpan(value.streamingDependencies)) { return false; }
			if (!verifier.CheckSpan(value.streamingFallbackRanges)) { return false; }
			return true;
		}
	};
	template<> struct ProductTraits<::zen::SkeletonJointProduct> final
	{
		static constexpr uint32_t kVersion{ 0x41FAA31Au };
		static constexpr uint32_t kSize{ 56u };
		static constexpr uint32_t kTypeKey{ 0x9820D176u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SkeletonJointProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SkeletonProduct> final
	{
		static constexpr uint32_t kVersion{ 0xF9AD32AAu };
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
		static constexpr uint32_t kVersion{ 0xE368D2FBu };
		static constexpr uint32_t kSize{ 80u };
		static constexpr uint32_t kTypeKey{ 0xD793D2D1u }; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別
		[[nodiscard]] static bool VerifyReferences(ProductVerifier&, const ::zen::SkinnedMeshLodProduct&) noexcept { return true; }
	};
	template<> struct ProductTraits<::zen::SkinnedMeshProduct> final
	{
		static constexpr uint32_t kVersion{ 0xAEC1D537u };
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
