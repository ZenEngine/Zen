#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	class MaterialSystem;   // ZnRenderer/MaterialSystem.h

	/** 地形の固定仕様(ZnTerrainCook/TerrainProduct.h と同値。Renderer は Engine/TerrainCook を知らない)。 */
	inline constexpr uint32_t kTerrainRenderSamplesPerNode{ 257 };
	inline constexpr uint32_t kTerrainRenderQuadsPerNode{ 256 };
	inline constexpr uint32_t kTerrainRenderPatchesPerSide{ 32 };   // 8 quad × 32 = 256
	inline constexpr uint32_t kTerrainRenderPatchVerticesSide{ 9 }; // 9×9 = 81v / 8×8×2 = 128t
	inline constexpr uint32_t kTerrainRenderMeshletsPerNode{ kTerrainRenderPatchesPerSide * kTerrainRenderPatchesPerSide }; // 1024
	inline constexpr uint32_t kTerrainRenderVerticesPerNode{ kTerrainRenderMeshletsPerNode * 81 }; // 82,944
	inline constexpr uint32_t kTerrainRenderMaxLayers{ 4 };
	inline constexpr uint32_t kTerrainRenderInvalidNode{ 0xFFFFFFFFu };

	/** ブリッジが cooked ノード 1 個ぶんを詰める入力(CPU 側)。 */
	struct TerrainNodeDesc final
	{
		uint32_t lod{ 0 };
		int32_t gridX{ 0 };
		int32_t gridZ{ 0 };
		float minHeight{ 0.0f };
		float maxHeight{ 0.0f };
		uint32_t childBase{ kTerrainRenderInvalidNode }; // 子 (dx,dz) = childBase + dz*gridW(lod-1) + dx
		Span<const uint16_t> heights{};                  // 257² R16_UNORM(空 = 高さ無し=生成失敗)
		Span<const uint8_t> materialIds{};               // 257² u8(空 = 全 0)
	};

	/** 地表マテリアル層(bindless index 解決済み)。GPU 側 TerrainLayerGpu と 1:1(32B)。 */
	struct TerrainLayerDesc final
	{
		uint32_t albedoSrv{ 0xFFFFFFFFu };
		uint32_t normalSrv{ 0xFFFFFFFFu };
		uint32_t armSrv{ 0xFFFFFFFFu };
		float tilingMeters{ 4.0f };
		float heightBlendSharpness{ 0.2f };
	};

	/** ブリッジが Res(Engine)から詰める地形全体の view(Renderer は Engine 型を知らない)。 */
	struct TerrainRenderView final
	{
		float originX{ 0.0f };
		float originY{ 0.0f };
		float originZ{ 0.0f };
		float sampleSpacing{ 0.5f };
		float heightOffset{ 0.0f };  // h = heightOffset + u16/65535 * heightScale
		float heightScale{ 1.0f };
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };
		uint32_t lodCount{ 5 };
		uint32_t rootCount{ 0 };
		Span<const TerrainNodeDesc> nodes{};   // 粗→細(ルート先頭)
		Span<const TerrainLayerDesc> layers{}; // ≤4
	};

	/** GPU 側の層テーブル要素(TerrainResolve.slang の TerrainLayerGpu と 1:1)。 */
	struct TerrainLayerGpu final
	{
		uint32_t albedoSrv;
		uint32_t normalSrv;
		uint32_t armSrv;
		uint32_t _pad0;
		float tilingMeters;
		float heightBlendSharpness;
		float _pad1;
		float _pad2;
	};
	static_assert(sizeof(TerrainLayerGpu) == 32);

	/**
	* ノード別のマテリアルパラメータブロック(32B = 既定マテリアル GpuMaterial と同サイズ。
	* MeshMaterialBinding.paramOffset が指し、TerrainResolve.slang が Load<TerrainNodeParams> で読む)。
	*/
	struct TerrainNodeParamsGpu final
	{
		uint32_t materialIdSrv;  // R8_Unorm 257²(無効 = 全 0 = 層 0)
		uint32_t layerTableSrv;  // TerrainLayerGpu[layerCount](raw SRV)
		uint32_t layerCount;
		uint32_t flags;
		float originX;           // ノード (-x,-z) 角のワールド XZ
		float originZ;
		float sizeMeters;        // ノード辺長
		float _pad;
	};
	static_assert(sizeof(TerrainNodeParamsGpu) == 32);

	/** ノード 1 個ぶんの GPU 実体(テクスチャは全ノード常駐。頂点バッファは TerrainFeature が cut に応じて生成)。 */
	struct TerrainNodeRenderResource final
	{
		rhi::TextureHandle height{};          // R16_Unorm 257²
		rhi::TextureHandle materialId{};      // R8_Unorm 257²(無効 = 無し)
		uint32_t heightSrv{ 0xFFFFFFFFu };
		uint32_t materialIdSrv{ 0xFFFFFFFFu };
		uint32_t paramOffset{ 0 };            // MaterialSystem 内の TerrainNodeParamsGpu ブロック
		uint32_t lod{ 0 };
		int32_t gridX{ 0 };
		int32_t gridZ{ 0 };
		float minHeight{ 0.0f };
		float maxHeight{ 0.0f };
		uint32_t childBase{ kTerrainRenderInvalidNode };
	};

	/**
	* 地形の per-asset render resource(Resource 層 GPU 実体。RenderTerrainSystem が Guid+世代キーで所有)。
	* - ノード別 R16 高さ / R8 マテリアル ID テクスチャ(bindless SRV)
	* - 層テーブル(raw SRV)+ ノード別 32B パラメータブロック(MaterialSystem に登録)
	* - LOD 段ごとの**共有トポロジ mesh**(1024 meshlet × 81v/128t の固定格子。頂点は cut 中ノードごとに
	*   TerrainFeature が GPU 生成し、MeshInstance の頂点 SRV 差し替えで描く=既存 meshlet 経路を無改造で流用)
	*/
	class ZNRENDERER_API TerrainRenderResource final
	{
	public:
		TerrainRenderResource() = default;
		~TerrainRenderResource() = default;
		TerrainRenderResource(TerrainRenderResource&&) noexcept = default;
		TerrainRenderResource& operator=(TerrainRenderResource&&) noexcept = default;
		TerrainRenderResource(const TerrainRenderResource&) = delete;
		TerrainRenderResource& operator=(const TerrainRenderResource&) = delete;

		[[nodiscard]] static std::unique_ptr<TerrainRenderResource> Create(
			rhi::Device& device, GpuUploadManager& uploads, MaterialSystem& materials, const TerrainRenderView& view);

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const noexcept { return !_nodes.empty(); }
		[[nodiscard]] Span<const TerrainNodeRenderResource> Nodes() const noexcept
		{
			return Span<const TerrainNodeRenderResource>{ _nodes.data(), _nodes.size() };
		}
		[[nodiscard]] uint32_t RootCount() const noexcept { return _rootCount; }
		[[nodiscard]] uint32_t LodCount() const noexcept { return _lodCount; }
		[[nodiscard]] uint32_t SectorsX() const noexcept { return _sectorsX; }
		[[nodiscard]] uint32_t SectorsZ() const noexcept { return _sectorsZ; }
		[[nodiscard]] float SampleSpacing() const noexcept { return _sampleSpacing; }
		[[nodiscard]] float SectorSizeMeters() const noexcept { return _sampleSpacing * kTerrainRenderQuadsPerNode; }
		[[nodiscard]] float HeightOffset() const noexcept { return _heightOffset; }
		[[nodiscard]] float HeightScale() const noexcept { return _heightScale; }
		[[nodiscard]] const Vector3f& Origin() const noexcept { return _origin; }
		[[nodiscard]] uint32_t GridWidth(uint32_t lod) const noexcept { return (_sectorsX + (1u << lod) - 1) >> lod; }
		[[nodiscard]] uint32_t GridHeight(uint32_t lod) const noexcept { return (_sectorsZ + (1u << lod) - 1) >> lod; }
		[[nodiscard]] uint32_t ChildIndex(uint32_t nodeIndex, uint32_t dx, uint32_t dz) const noexcept;
		/** (lod, gx, gz) → node index(格子外 = invalid)。 */
		[[nodiscard]] uint32_t NodeAt(uint32_t lod, int32_t gx, int32_t gz) const noexcept;
		/** LOD 段の共有トポロジ mesh(meshlet 球は xz 正確・y はこの地形の全高範囲)。 */
		[[nodiscard]] const StaticMeshRenderResource& Topology(uint32_t lod) const noexcept { return _topology[lod]; }
		[[nodiscard]] uint32_t LayerTableSrv() const noexcept { return _layerTableSrv; }
		[[nodiscard]] uint32_t LayerCount() const noexcept { return _layerCount; }

	private:
		std::vector<TerrainNodeRenderResource> _nodes{};
		std::vector<uint32_t> _nodeIndexByLod[16]{}; // (lod)[gz*gridW+gx] → node index
		std::vector<StaticMeshRenderResource> _topology{};
		rhi::BufferHandle _layerTable{};
		uint32_t _layerTableSrv{ 0xFFFFFFFFu };
		uint32_t _layerCount{ 0 };
		uint32_t _rootCount{ 0 };
		uint32_t _lodCount{ 0 };
		uint32_t _sectorsX{ 0 };
		uint32_t _sectorsZ{ 0 };
		float _sampleSpacing{ 0.5f };
		float _heightOffset{ 0.0f };
		float _heightScale{ 1.0f };
		Vector3f _origin{ 0.0f, 0.0f, 0.0f };
	};
}
