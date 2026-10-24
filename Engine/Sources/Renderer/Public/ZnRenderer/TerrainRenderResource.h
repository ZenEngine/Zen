#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnMeshCook/RenderMesh.h> // RenderMeshData(共有トポロジの事前構築 = ワーカーで作れる CPU データ)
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

	/** 地形の固定仕様(ZnTerrainCook/TerrainProduct.h と同値。Renderer は Engine を知らない。TerrainCook は編集セッションの純関数のみ使う)。 */
	inline constexpr uint32_t kTerrainRenderSamplesPerNode{ 257 };
	inline constexpr uint32_t kTerrainRenderQuadsPerNode{ 256 };
	inline constexpr uint32_t kTerrainRenderPatchesPerSide{ 32 };   // 8 quad × 32 = 256
	inline constexpr uint32_t kTerrainRenderPatchVerticesSide{ 9 }; // 9×9 = 81v / 8×8×2 = 128t
	inline constexpr uint32_t kTerrainRenderMeshletsPerNode{ kTerrainRenderPatchesPerSide * kTerrainRenderPatchesPerSide }; // 1024
	inline constexpr uint32_t kTerrainRenderVerticesPerNode{ kTerrainRenderMeshletsPerNode * 81 }; // 82,944
	inline constexpr uint32_t kTerrainRenderMaxLayers{ 16 };
	inline constexpr uint32_t kTerrainRenderInvalidNode{ 0xFFFFFFFFu };
	/**
	* WorldData 行のスロット数(ZnShaders.Terrain.WorldData の kTerrainWorldDataSlot* / Engine の TerrainWorldDataSlot と同値)。
	* 0 = Height / 1 = Slope / 2 = Curvature / 3 = MaterialId / 4 = Flow / 5 = Occlusion / 6 = DistanceWater / 7 = DistanceRoad /
	* 8 = DistanceObject / 9 = Occupancy / 10..13 = Paint0..3 / 14 = BiomeId / 15 = BiomeWeight / 16 = Relief / 17 = SunExposure。
	* スロット 4.. は「追加層」として TerrainNodeDesc::worldDataExtra[slot − 4] で受ける(全て R8_Unorm 257²)。
	*/
	inline constexpr uint32_t kTerrainRenderWorldDataSlotCount{ 18 };
	inline constexpr uint32_t kTerrainRenderWorldDataExtraFirstSlot{ 4 };
	inline constexpr uint32_t kTerrainRenderWorldDataExtraCount{ kTerrainRenderWorldDataSlotCount - kTerrainRenderWorldDataExtraFirstSlot };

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
		Span<const uint8_t> slope{};                     // WorldData Slope(u8 = 度/90×255。空 = 旧 cooked)
		Span<const uint8_t> curvature{};                 // WorldData Curvature(u8 128 中心。空 = 旧 cooked)
		/** WorldData の追加層(スロット 4..17 = index + kTerrainRenderWorldDataExtraFirstSlot。u8 257²。空 = 層なし)。 */
		Span<const uint8_t> worldDataExtra[kTerrainRenderWorldDataExtraCount]{};
	};

	/**
	* WorldData テーブルの 1 行(72B = 18 スロット × 4B。ノード index = 行。ZnShaders.Terrain.WorldData の行レイアウトと 1:1)。
	* 列 = 層スロット(kTerrainRenderWorldDataSlotCount の並び)。無効 = 0xFFFFFFFF(サンプラは層なしを返す)。
	*/
	struct TerrainWorldDataRowGpu final
	{
		uint32_t srv[kTerrainRenderWorldDataSlotCount]{
			0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
			0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
			0xFFFFFFFFu, 0xFFFFFFFFu };
	};
	static_assert(sizeof(TerrainWorldDataRowGpu) == 72);
	inline constexpr uint32_t kTerrainWorldDataRowStride{ 72 };
	static_assert(kTerrainWorldDataRowStride == kTerrainRenderWorldDataSlotCount * sizeof(uint32_t));

	/**
	* WorldData の参照一式(48B。配置 CS 等が world XZ → ノード → テクセルを引くための定数。
	* ZnShaders.Terrain.WorldData の TerrainWorldDataParams と 1:1。ノード index は粗→細・LOD 内 z 優先の採番規約
	* (TerrainProduct.h)から算術で求める = 索引テーブル不要)。origin/heightOffset は resource 座標(entity の平行移動は
	* 利用側が足す)。
	*/
	struct TerrainWorldDataGpu final
	{
		uint32_t tableSrv{ 0xFFFFFFFFu }; // TerrainWorldDataRowGpu[nodeCount](raw SRV)
		uint32_t sectorsX{ 0 };
		uint32_t sectorsZ{ 0 };
		uint32_t lodCount{ 0 };
		float originX{ 0.0f };
		float originZ{ 0.0f };
		float sectorSizeMeters{ 128.0f };
		float sampleSpacing{ 0.5f };
		float heightOffset{ 0.0f };
		float heightScale{ 1.0f };
		uint32_t nodeCount{ 0 };
		uint32_t _pad{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return tableSrv != 0xFFFFFFFFu && nodeCount != 0; }
	};
	static_assert(sizeof(TerrainWorldDataGpu) == 48);

	/** 地表マテリアル層(bindless index 解決済み)。GPU 側 TerrainLayerGpu と 1:1(32B)。 */
	struct TerrainLayerDesc final
	{
		uint32_t albedoSrv{ 0xFFFFFFFFu };
		uint32_t normalSrv{ 0xFFFFFFFFu };
		uint32_t armSrv{ 0xFFFFFFFFu };
		float tilingMeters{ 4.0f };
		float heightBlendSharpness{ 0.2f };
		// 被覆ルール(TerrainSurfaceComposite.md §2.3。strength 0 = 無効)。
		float coverageSlopeStartDeg{ 0.0f };
		float coverageSlopeEndDeg{ 90.0f };
		float coverageHeightStart{ 0.0f };
		float coverageHeightEnd{ 0.0f };
		float coverageStrength{ 0.0f };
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
		Span<const TerrainLayerDesc> layers{}; // ≤16
		/**
		* 共有トポロジ(LOD 段ごと・lodCount 個)の事前構築(TerrainRenderResource::BuildTopology)。空なら Create が作る。
		* 頂点/インデックス列の生成は Debug で ~90 ms(5 段)かかる純 CPU 処理なので、世代切り替えの準備ではワーカーで作って渡す
		* (ResourceGenerationSwap.md §2.2)。
		*/
		Span<const RenderMeshData> topology{};
		/**
		* 共有トポロジの **GPU 実体**(RenderTerrainSystem が {sampleSpacing, heightOffset, heightScale, lodCount} で所有・
		* 参照カウント)。lodCount 個あれば Create はトポロジを作らず非所有で参照する(世代切り替えで同じ内容を GPU 化し直さない
		* = ResourceGenerationSwap.md §3-6)。空なら Create が自前で作って所有する(テスト / 所有者無し)。
		*/
		Span<const StaticMeshRenderResource> sharedTopology{};
	};

	/** GPU 側の層テーブル要素(48B。TerrainResolve.slang の TerrainLayerGpu と 1:1)。 */
	struct TerrainLayerGpu final
	{
		uint32_t albedoSrv;
		uint32_t normalSrv;
		uint32_t armSrv;
		uint32_t flags;                 // 予約(bit0 = 被覆ルール有効 = coverageStrength > 0)
		float tilingMeters;
		float heightBlendSharpness;
		float coverageSlopeStartDeg;
		float coverageSlopeEndDeg;
		float coverageHeightStart;
		float coverageHeightEnd;
		float coverageStrength;
		float _pad0;
	};
	static_assert(sizeof(TerrainLayerGpu) == 48);
	inline constexpr uint32_t kTerrainLayerGpuStride{ 48 };

	/**
	* ノード別のマテリアルパラメータブロック(48B。MaterialSystem::RegisterBlock は 16B 整列の任意長。
	* MeshMaterialBinding.paramOffset が指し、TerrainResolve.slang が Load<TerrainNodeParams> で読む)。
	* 後半 16B は地表合成テクスチャ(TerrainSurfaceComposite.md §4.1)の口: param block は不変なので、
	* 変化する 3 面の SRV は resource が持つ**地表テーブル**(ノード数 × TerrainSurfaceRowGpu 16B)に置き、
	* ここにはテーブル SRV とこのノードの行 index、ガター補正の uv 変換係数だけを置く。
	*/
	struct TerrainNodeParamsGpu final
	{
		uint32_t materialIdSrv;  // R8_Unorm 257²(無効 = 全 0 = 層 0)
		uint32_t layerTableSrv;  // TerrainLayerGpu[layerCount](raw SRV・stride 48)
		uint32_t layerCount;
		uint32_t flags;
		float originX;           // ノード (-x,-z) 角のワールド XZ
		float originZ;
		float sizeMeters;        // ノード辺長
		float _pad;
		uint32_t surfaceTableSrv;   // TerrainSurfaceRowGpu[nodeCount](raw SRV・stride 16)
		uint32_t surfaceIndex;      // このノードの行(= node index)
		float surfaceUvScale;       // uvT = uv0 * scale + offset(= texels/size, gutter/size。TerrainSurfaceComposite.md §4.1)
		float surfaceUvOffset;
	};
	static_assert(sizeof(TerrainNodeParamsGpu) == 48);

	/**
	* 地表テーブルの 1 行(16B)。cut に入ったノードの合成テクスチャ 3 面(pool 貸与)を TerrainFeature が書き、
	* 出たら flags=0 に戻す。flags=0 の行を引いたリゾルブは合成無し=エラー色(TerrainSurfaceErrorColor)。
	*/
	struct TerrainSurfaceRowGpu final
	{
		uint32_t albedoSrv{ 0xFFFFFFFFu };  // 合成 Albedo(RGBA8。a = 代表高さ)
		uint32_t normalSrv{ 0xFFFFFFFFu };  // 合成 Normal(RG8 接空間 xy*0.5+0.5)
		uint32_t paramsSrv{ 0xFFFFFFFFu };  // 合成 Surface(AO / roughness / metallic / 優勢層)
		uint32_t flags{ 0 };                // bit0 = 有効
	};
	static_assert(sizeof(TerrainSurfaceRowGpu) == 16);
	inline constexpr uint32_t kTerrainSurfaceRowStride{ 16 };

	/**
	* ノード 1 個ぶんの GPU 実体(テクスチャは全ノード常駐。頂点バッファは TerrainFeature が cut に応じて生成)。
	*
	* **テクスチャ = 層(スロット)ごとの Texture2DArray の 1 スライス**(ProceduralLandscape.md §4.4 / ResourceGenerationSwap.md §0.3)。
	* 配列の実体は resource が所有し(LayerTexture(slot))、ここにあるハンドルは **その配列の非所有の別名**(無効 = そのノードに
	* その層が無い)。`*Srv` は「その 1 スライスだけを見る Texture2DArray ビュー」(firstSlice = slice, sliceCount = 1)なので、
	* シェーダは Texture2DArray<float> として slice 0 を Load する(行テーブルの SRV も同じ)。
	* ノードを 1 枚ずつ D3D12 リソースにしないのは、生成コスト(世代切り替え)と、後段のストリーミング(スライス = 常駐枠。
	* 退避/常駐は slice の付け替え = 読み手は行テーブルの SRV 差し替えだけで気づかない)のため。
	*/
	struct TerrainNodeRenderResource final
	{
		rhi::TextureHandle height{};          // R16_Unorm 257²(= LayerTexture(0) の別名。非所有)
		rhi::TextureHandle materialId{};      // R8_Unorm 257²(無効 = 無し)
		rhi::TextureHandle slope{};           // R8_Unorm 257²(WorldData。無効 = 旧 cooked)
		rhi::TextureHandle curvature{};       // R8_Unorm 257²
		/** WorldData 追加層(スロット 4..15。無効 = 層なし。編集セッションは触らない = 再 cook が正本)。 */
		rhi::TextureHandle worldDataExtra[kTerrainRenderWorldDataExtraCount]{};
		uint32_t slice{ 0xFFFFFFFFu };        // 全層共通のスライス(今は = ノード index。ストリーミングで常駐枠になる)
		uint32_t heightSrv{ 0xFFFFFFFFu };
		uint32_t materialIdSrv{ 0xFFFFFFFFu };
		uint32_t slopeSrv{ 0xFFFFFFFFu };
		uint32_t curvatureSrv{ 0xFFFFFFFFu };
		uint32_t worldDataExtraSrv[kTerrainRenderWorldDataExtraCount]{
			0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
			0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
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
		/**
		* 共有トポロジ(LOD 段ごと)を CPU で作る(純関数・スレッド自由)。Create の view.topology に渡すと GPU 化だけになる。
		* パラメータは Create と同じ(sampleSpacing / heightOffset / heightScale / lodCount)。
		*/
		[[nodiscard]] static std::vector<RenderMeshData> BuildTopology(float sampleSpacing, float heightOffset, float heightScale, uint32_t lodCount);

		/**
		* 生成ごとに一意な通し番号(1 始まり)。GPU 実体を掴む側(編集セッション・侵食ベイク)が「同じ実体か」を
		* ポインタでなくこれで比べる(差し替え後に解放済みアドレスが再利用されても取り違えない)。
		*/
		[[nodiscard]] uint64_t Serial() const noexcept { return _serial; }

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
		/** LOD 段の共有トポロジ mesh(meshlet 球は xz 正確・y はこの地形の全高範囲)。所有 / 非所有(RenderTerrainSystem 共有)どちらも同じ口。 */
		[[nodiscard]] const StaticMeshRenderResource& Topology(uint32_t lod) const noexcept
		{
			return _sharedTopology.empty() ? _topology[lod] : _sharedTopology[lod];
		}
		[[nodiscard]] bool OwnsTopology() const noexcept { return _sharedTopology.empty(); }
		/**
		* 層(WorldData スロット 0..15: 0 高さ R16 / 1 傾斜 / 2 曲率 / 3 マテリアル ID / 4.. 追加層)の Texture2DArray
		* (スライス = ノード)。無効 = その層は無い。ノードの 1 スライスを読む/書くときは `TerrainNodeRenderResource::slice` で
		* サブリソースを指定する(RenderGraph の Slice ビュー / CopyTextureToBuffer の arraySlice / UploadTexture の slice)。
		*/
		[[nodiscard]] rhi::TextureHandle LayerTexture(uint32_t slot) const noexcept
		{
			return slot < kTerrainRenderWorldDataSlotCount ? _layerArrays[slot] : rhi::TextureHandle{};
		}
		[[nodiscard]] uint32_t LayerTableSrv() const noexcept { return _layerTableSrv; }
		/**
		* 層のテクスチャ SRV を書き換える(テクスチャが後から表示できるようになった / 世代が替わった)。層テーブルの 1 行だけを
		* アップロードする。変化が無ければ何もしない。true = 書き換えた。
		*/
		bool SetLayerTextures(GpuUploadManager& uploads, uint32_t layer, uint32_t albedoSrv, uint32_t normalSrv, uint32_t armSrv);
		/** 層の今のテクスチャ SRV(範囲外 = 全て無効)。 */
		void GetLayerTextures(uint32_t layer, uint32_t& outAlbedoSrv, uint32_t& outNormalSrv, uint32_t& outArmSrv) const noexcept;
		[[nodiscard]] uint32_t LayerCount() const noexcept { return _layerCount; }
		/** 地表テーブル(ノード数 × 16B raw。行の書き込みは TerrainFeature が GpuUploadManager 経由で行う)。 */
		[[nodiscard]] rhi::BufferHandle SurfaceTable() const noexcept { return _surfaceTable; }
		[[nodiscard]] uint32_t SurfaceTableSrv() const noexcept { return _surfaceTableSrv; }
		/** WorldData 参照(全ノード常駐。origin は resource 座標)。テーブル未生成なら IsValid()=false。 */
		[[nodiscard]] const TerrainWorldDataGpu& WorldData() const noexcept { return _worldData; }

		/**
		* WorldData の u8 追加層(スロット 4..15)1 ノードぶん(257²)を上書きする(エディタの WorldData ペイント。
		* ProceduralLandscape.md §13.5)。層のテクスチャが無ければ作り、行テーブルの SRV を書き換える(次フレームから
		* サンプラ/地表合成/実行時生成が読む)。nodeIndex / slot が範囲外・data が短い = false。
		*/
		bool UploadWorldDataLayer(rhi::Device& device, GpuUploadManager& uploads, uint32_t nodeIndex, uint32_t slot, Span<const uint8_t> data);

	private:
		uint64_t _serial{ 0 };
		std::vector<TerrainNodeRenderResource> _nodes{};
		std::vector<uint32_t> _nodeIndexByLod[16]{}; // (lod)[gz*gridW+gx] → node index
		rhi::TextureHandle _layerArrays[kTerrainRenderWorldDataSlotCount]{}; // 層ごとの Texture2DArray(所有。ノード = スライス)
		std::vector<StaticMeshRenderResource> _topology{};         // 所有(view.sharedTopology が空のとき)
		Span<const StaticMeshRenderResource> _sharedTopology{};   // 非所有(RenderTerrainSystem の共有トポロジ。寿命は所有者が保証)
		rhi::BufferHandle _layerTable{};
		std::vector<TerrainLayerGpu> _layerRows{}; // 層テーブルの CPU 側の写し(SetLayerTextures が 1 行ずつ書き直す)
		uint32_t _layerTableSrv{ 0xFFFFFFFFu };
		rhi::BufferHandle _surfaceTable{};
		uint32_t _surfaceTableSrv{ 0xFFFFFFFFu };
		rhi::BufferHandle _worldDataTable{};
		TerrainWorldDataGpu _worldData{};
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
