#pragma once
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/** サブメッシュ(マテリアルスロット単位の描画範囲)。 */
	struct SubMesh final
	{
		uint32_t indexCount{ 0 };
		uint32_t firstIndex{ 0 };
		int32_t baseVertex{ 0 };
		uint32_t materialSlot{ 0 };
	};

	/**
	* 実行時の静的メッシュ(GPU 頂点/インデックスバッファ + サブメッシュ範囲)。
	* 頂点は bindless vertex-pulling 用に ShaderResource、インデックスは Index バッファ。
	* Phase2 でメッシュアセット(Archive/.znas)からこれを生成し MeshFeature が描画する土台。
	* 現状は型と GPU 生成/破棄のみ(まだ描画には未配線)。
	*/
	class StaticMesh final
	{
	public:
		StaticMesh() = default;
		StaticMesh(StaticMesh&&) noexcept = default;
		StaticMesh& operator=(StaticMesh&&) noexcept = default;
		StaticMesh(const StaticMesh&) = delete;
		StaticMesh& operator=(const StaticMesh&) = delete;

		/** CPU データ(インターリーブ頂点 + インデックス)から GPU バッファを生成する(Upload メモリ)。 */
		static StaticMesh Create(
			rhi::Device& device,
			Span<const std::byte> vertexData, uint32_t vertexStride,
			Span<const std::byte> indexData, rhi::IndexFormat indexFormat,
			Span<const SubMesh> subMeshes,
			const char8_t* debugName = u8"StaticMesh");

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const { return _vertexBuffer.IsValid() && _indexBuffer.IsValid(); }
		[[nodiscard]] rhi::BufferHandle VertexBuffer() const { return _vertexBuffer; }
		[[nodiscard]] rhi::BufferHandle IndexBuffer() const { return _indexBuffer; }
		[[nodiscard]] uint32_t VertexStride() const { return _vertexStride; }
		[[nodiscard]] uint32_t IndexSizeInBytes() const { return _indexSizeInBytes; }
		[[nodiscard]] rhi::IndexFormat GetIndexFormat() const { return _indexFormat; }
		[[nodiscard]] const std::vector<SubMesh>& SubMeshes() const { return _subMeshes; }

	private:
		rhi::BufferHandle _vertexBuffer{};
		rhi::BufferHandle _indexBuffer{};
		uint32_t _vertexStride{ 0 };
		uint32_t _indexSizeInBytes{ 0 };
		rhi::IndexFormat _indexFormat{ rhi::IndexFormat::Uint16 };
		std::vector<SubMesh> _subMeshes{};
	};
}
