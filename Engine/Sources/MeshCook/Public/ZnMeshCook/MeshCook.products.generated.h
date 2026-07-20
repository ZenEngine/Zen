// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnMeshCook/RenderMesh.h>

namespace zen
{
	template<> struct ProductTraits<::zen::AnimClipProduct> final
	{
		static constexpr uint32_t kVersion{ 0x01378266u };
		static constexpr uint32_t kSize{ 48u };
	};
	template<> struct ProductTraits<::zen::AnimRootMotionKey> final
	{
		static constexpr uint32_t kVersion{ 0x44110695u };
		static constexpr uint32_t kSize{ 28u };
	};
	template<> struct ProductTraits<::zen::MeshProduct> final
	{
		static constexpr uint32_t kVersion{ 0xDA62BAA1u };
		static constexpr uint32_t kSize{ 100u };
	};
	template<> struct ProductTraits<::zen::SkeletonJointProduct> final
	{
		static constexpr uint32_t kVersion{ 0x0F5E1A99u };
		static constexpr uint32_t kSize{ 56u };
	};
	template<> struct ProductTraits<::zen::SkeletonProduct> final
	{
		static constexpr uint32_t kVersion{ 0xD88298CEu };
		static constexpr uint32_t kSize{ 20u };
	};
	template<> struct ProductTraits<::zen::SkinnedMeshProduct> final
	{
		static constexpr uint32_t kVersion{ 0xFF84D024u };
		static constexpr uint32_t kSize{ 184u };
	};
	template<> struct ProductTraits<::zen::StaticMeshMeshletLod> final
	{
		static constexpr uint32_t kVersion{ 0x402661C2u };
		static constexpr uint32_t kSize{ 12u };
	};
	template<> struct ProductTraits<::zen::StaticMeshSubMesh> final
	{
		static constexpr uint32_t kVersion{ 0x08971346u };
		static constexpr uint32_t kSize{ 12u };
	};
}
