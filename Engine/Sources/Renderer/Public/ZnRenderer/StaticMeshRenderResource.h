#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	struct RenderMeshData;  // ZnMeshCook/RenderMesh.h(cooked CPU payload)

	/** サブメッシュ(マテリアルスロット単位の描画範囲)。 */
	struct SubMesh final
	{
		uint32_t indexCount{ 0 };
		uint32_t firstIndex{ 0 };
		int32_t baseVertex{ 0 };
		uint32_t materialSlot{ 0 };
	};

	/**
	* メッシュの per-asset render resource(GPU 頂点/インデックスバッファ + サブメッシュ範囲)。
	* `StaticMeshAsset` が所有する「Resource 層」。頂点は bindless vertex-pulling 用に ShaderResource。
	* これ自体は識別子を持たず直列化もされない(直列化形は RenderMeshData / .znasset)。
	*/
	class ZNRENDERER_API StaticMeshRenderResource final
	{
	public:
		StaticMeshRenderResource() = default;
		StaticMeshRenderResource(StaticMeshRenderResource&&) noexcept = default;
		StaticMeshRenderResource& operator=(StaticMeshRenderResource&&) noexcept = default;
		StaticMeshRenderResource(const StaticMeshRenderResource&) = delete;
		StaticMeshRenderResource& operator=(const StaticMeshRenderResource&) = delete;

		/**
		* CPU データ(インターリーブ頂点 + インデックス)から GPU バッファを生成する(Default ヒープ常駐)。
		* 実データは uploads のバッチ転送で描画前に GPU へコピーされる(呼び側での完了待ちは不要)。
		*/
		static StaticMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads,
			Span<const std::byte> vertexData, uint32_t vertexStride,
			Span<const std::byte> indexData, rhi::IndexFormat indexFormat,
			Span<const SubMesh> subMeshes,
			const char8_t* debugName = u8"StaticMesh");

		/** cooked payload(RenderMeshData)から生成する(StaticMeshVertex=32B, uint32 index)。 */
		static StaticMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads, const RenderMeshData& data, const char8_t* debugName = u8"StaticMesh");

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const { return _vertexBuffer.IsValid() && _indexBuffer.IsValid(); }
		[[nodiscard]] rhi::BufferHandle VertexBuffer() const { return _vertexBuffer; }
		[[nodiscard]] rhi::BufferHandle IndexBuffer() const { return _indexBuffer; }
		[[nodiscard]] uint32_t VertexStride() const { return _vertexStride; }
		[[nodiscard]] uint32_t IndexSizeInBytes() const { return _indexSizeInBytes; }
		[[nodiscard]] rhi::IndexFormat GetIndexFormat() const { return _indexFormat; }
		[[nodiscard]] const std::vector<SubMesh>& SubMeshes() const { return _subMeshes; }

		/** ローカル空間 AABB(Create 時に頂点から算出。GI のプローブ配置などワールド範囲の見積もり用)。 */
		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }

	private:
		rhi::BufferHandle _vertexBuffer{};
		rhi::BufferHandle _indexBuffer{};
		uint32_t _vertexStride{ 0 };
		uint32_t _indexSizeInBytes{ 0 };
		rhi::IndexFormat _indexFormat{ rhi::IndexFormat::Uint16 };
		std::vector<SubMesh> _subMeshes{};
		Vector3f _boundsMin{ Vector3f::Zero };
		Vector3f _boundsMax{ Vector3f::Zero };
	};
}
