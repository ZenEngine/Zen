#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding / MeshHandle
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TerrainRenderResource.h> // TerrainWorldDataGpu(接地の高さ場 = 地形 WorldData)
#include <ZnRenderer/MeshletSceneTypes.h>
#include <ZnPlacementCook/PlacementProduct.h> // PlacedInstanceProduct(焼き込み配置の 16B レコード)
#include <ZnRenderer/PlacementViabilityGpu.h>  // PlacementInstrGpu(Runtime tier の viability 命令列)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class RenderMeshSystem;
	class GpuUploadManager;
	class ShaderLibrary;
	class PsoCache;
	class MeshletScene;
	class MeshletCullPass;
	class VisBufferPass;
	class VisBufferResolvePass;
	class MaterialShaderCache;
	class MaterialSystem;
	class RenderGraph;

	/** 八面体インポスタのアトラス分割(N×N 視線方向。上半球の hemi-octahedral 写像)。 */
	inline constexpr uint32_t kFoliageImpostorViewsPerAxis{ 8 };
	/** 1 視線方向のタイル(画素)。アトラスは (N·tile)²。 */
	inline constexpr uint32_t kFoliageImpostorTileSize{ 128 };

	/** 焼き込み配置のセクタ表(32B。CS が Load4 で読む)。 */
	struct FoliagePlacedSectorGpu final
	{
		float baseX{ 0.0f };  // sectorX × sectorSize
		float baseZ{ 0.0f };
		float minY{ 0.0f };
		float rangeY{ 0.0f };
		uint32_t firstInstance{ 0 };
		uint32_t count{ 0 };
		uint32_t pad0{ 0 };
		uint32_t pad1{ 0 };
	};
	static_assert(sizeof(FoliagePlacedSectorGpu) == 32);

	/** 散布 1 件の宣言(Foliage.md M7 第 2 版 = GPU 生成)。結線層(FoliageScatterRenderBinder)が作る。 */
	struct FoliageScatterDesc final
	{
		const StaticMeshRenderResource* mesh{ nullptr };
		std::vector<MeshMaterialBinding> slotMaterials{};
		Vector3f center{ 0.0f, 0.0f, 0.0f };
		float radius{ 30.0f };
		float density{ 2.0f };     // 本 / 100 m²
		uint32_t seed{ 1 };
		float minScale{ 0.8f };
		float maxScale{ 1.2f };
		bool randomYaw{ true };
		float slopeLimitDegrees{ 35.0f };
		float sinkDepth{ 0.05f };
		uint32_t maxInstances{ 4096 };
		uint32_t pickingId{ 0 };
		/**
		* 接地の高さ場 = 地形の WorldData(ProceduralLandscape.md §4 L0。全ノード常駐の R16 を CS が直接引く。
		* 旧来の R32F 焼き込みは廃止)。origin/heightOffset は entity の平行移動込みで結線層が詰める。
		* IsValid()=false なら平面(center.y)。
		*/
		TerrainWorldDataGpu worldData{};
		/** 距離フェード: cullDistance(m。0 = 無し)を超えたら置かず、その内側 fadeWidth でディザフェード。 */
		float cullDistance{ 0.0f };
		float fadeWidth{ 10.0f };
		/** カメラ追従の生成円(m。0 = 散布円全体を静的に生成)。>0 なら格子はカメラ中心で毎フレーム動く。 */
		float generationRadius{ 0.0f };
		/** 密度マップ(bindless SRV。0xFFFFFFFF = 無し)。散布正方 [center±radius]² を [0,1]² に写し R = 採用確率。 */
		uint32_t densitySrv{ 0xFFFFFFFFu };
		uint32_t densityWidth{ 0 };
		uint32_t densityHeight{ 0 };
		/** 風のプロファイル(M8): 強さ/速さの倍率(フラグ bit 16..31 に 8bit で載る。1.0 = 既定)。 */
		float windStrengthScale{ 1.0f };
		float windSpeedScale{ 1.0f };
		/**
		* 八面体インポスタ(M6): impostorDistance(m。0 = 使わない)より遠い個体は unit quad のビルボード
		* (第 2 範囲)で描き、±impostorFadeWidth/2 の帯でメッシュと補完ディザで入れ替える。アトラスは同じ
		* メッシュを共有し、初回は数フレームかけて焼く(焼き上がるまではメッシュで描く)。
		*/
		float impostorDistance{ 0.0f };
		float impostorFadeWidth{ 10.0f };
		/**
		* ペイント植生(元バッファモード): {x, y, z, yaw, scale} × N。非空なら格子生成の代わりにこの列を
		* そのまま置く(セル index = 要素 index)。距離フェードと風スケールは同じ規則で掛かる。
		*/
		std::vector<float> instanceData{};
		/**
		* 焼き込み配置(ProceduralLandscape.md §6.4/§6.6): 16B レコード列(1 セル = 1 レコード)+ セクタ表 +
		* レコード → セクタ index。非空なら instanceData より優先。位置 = placedOrigin + セクタ基準 + 量子化位置、
		* 回転 = smallest-three 四元数、スケール = f16。CPU に行列は作らない(CS がレコードから復元して直書き)。
		*/
		std::vector<PlacedInstanceProduct> placedRecords{};
		std::vector<FoliagePlacedSectorGpu> placedSectors{};
		std::vector<uint32_t> placedSectorIndex{};
		Vector3f placedOrigin{ 0.0f, 0.0f, 0.0f }; // 地形原点 + entity 平行移動
		float placedSectorSize{ 128.0f };
		/**
		* 実行時生成(ProceduralLandscape.md §7 Runtime tier): viability 命令列(GPU バックエンド ZnShaders.Placement.Viability)で
		* セルの採用を決める。非空なら hash 生成の格子(cellSize = footprint)に viability を掛ける:
		* 採用 = hash < acceptProbability × viability。種は [speciesLo, speciesHi) の hash 区間で選ぶ(1 範囲 = 1 種)。
		*/
		std::vector<PlacementInstrGpu> viabilityProgram{};
		std::vector<int32_t> viabilityCurvePoints{};
		int32_t heightOffsetFixed{ 0 };     // Height u16 → m(Q16.16。cook の offset/scale。entity の平行移動は含めない = 地形原点基準)
		int32_t heightScaleFixed{ 65536 };
		float footprintCellSize{ 4.0f };    // 格子セル(m)= 128 / 2^footprintLog2
		float acceptProbability{ 1.0f };    // density × セル面積 / 100
		float speciesLo{ 0.0f };            // 種選択の hash 区間
		float speciesHi{ 1.0f };
		float alignToNormal{ 0.0f };        // 0..1(法線整列)
		float slopeLimitTan{ 0.0f };        // 0 = 制限なし
		float sizeByViabilityMin{ 1.0f };
		float sizeByViabilityMax{ 1.0f };
		uint32_t biomeId{ 0xFFu };          // 0xFF = どのバイオームでも
		uint32_t biomeSlot{ 14u };          // バイオームを格納する WorldData 行(14 = BiomeId。表が Id 属性を指せば 10..13)
		bool useOccupancy{ true };          // Occupancy 層(焼き個体)がある場所には置かない
	};

	struct FoliageScatterHandle final
	{
		uint32_t index{ 0xFFFFFFFFu };
		[[nodiscard]] bool IsValid() const noexcept { return index != 0xFFFFFFFFu; }
	};

	/** 八面体アトラスのセル中心 → 視線方向(木ローカル・上半球)。シェーダ HemiOctDecode と同一。 */
	[[nodiscard]] ZNRENDERER_API Vector3f FoliageImpostorCellDirection(uint32_t cellX, uint32_t cellY, uint32_t viewsPerAxis);
	/**
	* 焼き込みビューの viewProj(正射影・reverse-Z)。カメラは center + dir·2r から center を見る。
	* 板の直径 = 2r が丁度 [-1,1] に写る(= 描画側 ApplyImpostorVertex の板の大きさと一致)。
	*/
	[[nodiscard]] ZNRENDERER_API Matrix44f FoliageImpostorViewProj(const Vector3f& center, float radius, const Vector3f& dir);

	/**
	* 範囲 1 つの状態(FoliageFeature::SetScatter のコマンドが運ぶ値)。メッシュは**キー**で指す(desc.mesh は使わない。
	* 適用側が RenderMeshSystem から引く)。
	* 適用側の規則: 範囲があり、形が同じなら、その場で定数だけ差し替える。形が違えば取り直す。
	*  - forceReacquire: 参照する資産が変わった = その場更新を試さずに取り直す。
	*  - sourceUnchanged: 元データ(desc.instanceData / placed* / viability*)は前回と同じで、desc に載せていない
	*    = 定数だけの更新。範囲が無い / 形が違う時は取り直せない(送る側の契約違反)。
	*/
	struct FoliageScatterState final
	{
		FoliageScatterObjectId object{};
		RenderAssetKey mesh{};
		FoliageScatterDesc desc{};
		bool forceReacquire{ false };
		bool sourceUnchanged{ false };
	};

	/**
	* 植生散布(GPU 生成)。散布 1 件 = MeshletScene のスロット範囲 1 つ(AcquireGpuInstanceRange)で、毎フレーム
	* compute(CsFoliageScatterGen)が範囲の全スロットへ 128B レコードを直接書く。CPU には個体が存在しない
	* (Horizon 型)。生成は (seed, ワールド格子セル) のハッシュだけの関数 = CPU 参照実装とビット一致。
	* 選択(エディタ)は pickingId の集合として持ち、選択アウトラインは VisBuffer から同 ID の画素をマスクする。
	* インポスタ(M6)は同じ散布に第 2 範囲(unit quad)を足し、生成 CS が距離でメッシュ/quad に書き分ける。
	*/
	class ZNRENDERER_API FoliageFeature final
	{
	public:
		static constexpr const char8_t* kFeatureName{ u8"FoliageFeature" };

		/** materialShaders/materials は無しでも動く(インポスタ無効 = テスト/ヘッドレス)。 */
		FoliageFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
			MaterialShaderCache* materialShaders = nullptr, MaterialSystem* materials = nullptr);
		~FoliageFeature();
		FoliageFeature(const FoliageFeature&) = delete;
		FoliageFeature& operator=(const FoliageFeature&) = delete;

		/** 散布を登録し、MeshletScene にスロット範囲を予約する。desc.mesh は非所有(呼び側が寿命を保証)。 */
		[[nodiscard]] FoliageScatterHandle Acquire(MeshletScene& scene, const FoliageScatterDesc& desc);
		/**
		* 既存の散布を desc で**その場更新**する(スロット範囲・元バッファを取り直さない)。結線層の Sync は entity の
		* transform 変化やプロパティ微調整でも毎回呼ばれるため、Release → Acquire を繰り返さないための入口。
		* 成立条件 = 範囲の形が変わらないこと: 同じメッシュ(GPU 実体)・同じスロット結線・同じ pickingId・同じ生成モードと
		* セル数・インポスタ有無が一致、かつ元データ(instanceData / placed* / viability*)の内容が一致。
		* 成立すれば中心・placedOrigin・WorldData・フェード/風/インポスタ距離などの毎フレーム定数を差し替えて true
		* (生成 CS は毎フレーム全セルを書き直す契約なので、次フレームから新しい値で並ぶ)。不成立は何もせず false
		* = 呼び側が Release → Acquire する。
		* sourceUnchanged=true は「元データ列は前回と同一」と呼び側が保証する(desc の元データ列は読まない・比較しない)。
		*/
		[[nodiscard]] bool TryUpdateInPlace(FoliageScatterHandle handle, const FoliageScatterDesc& desc, bool sourceUnchanged);
		void Release(MeshletScene& scene, FoliageScatterHandle handle);
		void ReleaseAll(MeshletScene& scene);

		/**
		* 地形の GPU 実体が retire される直前に呼ぶ(RenderResourceBridge の retire 通知)。WorldData テーブル tableSrv を参照している
		* 範囲の WorldData を無効(地形なし)に落とす。binder の再同期(新世代の Ready)までの数フレーム、解放済みの bindless 枠を
		* 生成 CS に読ませないため。範囲そのものは残す(再同期で TryUpdateInPlace / 再取得される)。
		*/
		void InvalidateWorldData(uint32_t tableSrv);

		/** 選択(アウトライン用)。pickingId 単位。 */
		void SetSelected(FoliageScatterHandle handle, bool selected);
		void ClearSelection();
		[[nodiscard]] Span<const uint32_t> SelectedPickingIds() const noexcept
		{
			return Span<const uint32_t>{ _selectedPickingIds.data(), _selectedPickingIds.size() };
		}

		/**
		* 全散布の生成 compute を graph へ積む(MeshletScene::FlushUploads の後・カリングの前。フレーム 1 回)。
		* cameraPos = メインビューのカメラ(距離フェード/カメラ追従格子/インポスタ切替の基準)。
		* 未焼きのインポスタアトラスがあれば、その焼き込み(1 フレーム 16 視線方向)も先に積む。
		*/
		void AddGeneratePasses(RenderGraph& graph, MeshletScene& scene, const Vector3f& cameraPos);

		[[nodiscard]] uint32_t ScatterCount() const noexcept { return _liveCount; }
		/** 散布のセル数(= 予約スロット数)。無効ハンドルは 0。 */
		[[nodiscard]] uint32_t CellCount(FoliageScatterHandle handle) const noexcept;
		/** インポスタ範囲の先頭スロット(無ければ 0xFFFFFFFF)。テスト用。 */
		[[nodiscard]] uint32_t ImpostorBaseSlot(FoliageScatterHandle handle) const noexcept;
		/** この散布のアトラスが焼き上がっているか(インポスタ無しは false)。 */
		[[nodiscard]] bool ImpostorReady(FoliageScatterHandle handle) const noexcept;
		/** インポスタ用 unit quad(テスト用。インポスタ無効時は無効リソース)。 */
		[[nodiscard]] const StaticMeshRenderResource& ImpostorQuad() const noexcept { return _quad; }

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		void SetScatter(FoliageScatterState state);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveScatter(FoliageScatterObjectId id);
		/** 選択の印(無い ID は何もしない。描画物ごとに覚えるので、作り直しても付いたまま)。 */
		void SetScatterSelected(FoliageScatterObjectId id, bool selected);
		/** この Feature の範囲を置く先と、資産の表(どちらも非所有)。コマンドの適用が使う。RenderScene が作る時に渡す。 */
		void BindScene(MeshletScene& scene, const RenderMeshSystem& meshSystem) noexcept
		{
			_meshletScene = &scene;
			_meshSystem = &meshSystem;
		}
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		// メッシュを desc.mesh の代わりに引数で受ける版(packet 経路はメッシュをキーで受け、適用の時に引く。公開の入口は desc.mesh を渡す)。
		[[nodiscard]] FoliageScatterHandle AcquireWithMesh(MeshletScene& scene, const FoliageScatterDesc& desc, const StaticMeshRenderResource* mesh);
		[[nodiscard]] bool TryUpdateInPlaceWithMesh(FoliageScatterHandle handle, const FoliageScatterDesc& desc,
			const StaticMeshRenderResource* mesh, bool sourceUnchanged);
		RenderObjectTable<FoliageScatterObjectId, TSelectableRenderObject<FoliageScatterHandle>> _sceneObjects{};
		MeshletScene* _meshletScene{ nullptr };          // コマンドの適用が範囲を置く先(非所有)
		const RenderMeshSystem* _meshSystem{ nullptr }; // 資産の表(非所有)
		struct ImpostorAtlas final
		{
			const StaticMeshRenderResource* mesh{ nullptr };
			std::vector<MeshMaterialBinding> slotMaterials{};
			rhi::TextureHandle albedo{};
			rhi::TextureHandle normal{};
			uint32_t paramOffset{ 0 };       // ImpostorParams(16B)のマテリアルブロック
			float boundsCenter[3]{ 0.0f, 0.0f, 0.0f };
			float boundsRadius{ 1.0f };
			uint32_t bakedViews{ 0 };        // 焼き済み視線方向数(N² で完成)
			bool bakeActive{ false };        // 焼き用シーンにメッシュを置いている
			bool written{ false };           // アトラスへ 1 度でも書いた(RG import の現在状態)
			MeshHandle bakeMesh{};
			uint32_t refCount{ 0 };
		};

		struct Scatter final
		{
			bool live{ false };
			bool selected{ false };
			uint32_t baseSlot{ 0 };
			uint32_t cellCount{ 0 };
			uint32_t cellsPerSide{ 0 };
			int32_t firstCellX{ 0 };
			int32_t firstCellZ{ 0 };
			float cellSize{ 1.0f };
			FoliageScatterDesc desc{};      // instanceData は GPU 化後に空にする
			rhi::BufferHandle sourceBuffer{}; // ペイント植生 / 焼き込み配置レコードの元バッファ(Upload 常駐)
			uint32_t sourceSrv{ 0xFFFFFFFFu };
			uint32_t sourceMode{ 0 };         // 0 = ハッシュ / 1 = ペイント / 2 = 焼き込み配置
			rhi::BufferHandle placedSectorBuffer{};
			rhi::BufferHandle placedIndexBuffer{};
			uint32_t placedSectorSrv{ 0xFFFFFFFFu };
			uint32_t placedIndexSrv{ 0xFFFFFFFFu };
			rhi::BufferHandle programBuffer{};  // Runtime tier: 命令列(24B × n)
			rhi::BufferHandle curveBuffer{};    // 曲線点(int32 × n)
			uint32_t programSrv{ 0xFFFFFFFFu };
			uint32_t curveSrv{ 0xFFFFFFFFu };
			uint32_t programCount{ 0 };
			uint32_t curveCount{ 0 };
			uint32_t placedSectorCount{ 0 };  // 焼き込み配置のセクタ表の要素数(その場更新の元データ比較用)
			uint32_t flagsExtra{ 0 };         // 風スケール(bit 16..31)
			GpuInstanceRangeTemplate record{}; // メッシュ範囲のレコード欄(生成 CS の定数へ転写)
			GpuInstanceRange range{};
			// インポスタ(第 2 範囲)。atlasIndex = 0xFFFFFFFF なら無し。
			uint32_t atlasIndex{ 0xFFFFFFFFu };
			GpuInstanceRangeTemplate impostorRecord{};
			GpuInstanceRange impostorRange{};
		};

		void RebuildSelectedIds();
		/** 散布が所有する元バッファ群(sourceBuffer / placed* / program / curve)を全て破棄する。 */
		void DestroyScatterBuffers(Scatter& scatter);
		[[nodiscard]] uint32_t AcquireAtlas(const StaticMeshRenderResource& mesh,
			const std::vector<MeshMaterialBinding>& slots, const GpuInstanceRangeTemplate& meshRecord);
		void ReleaseAtlas(uint32_t index);
		void EnsureBakePasses();
		void AddBakePasses(RenderGraph& graph);

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialShaderCache* _materialShaders{ nullptr };
		MaterialSystem* _materials{ nullptr };
		rhi::PipelineHandle _generatePipeline{};
		rhi::PipelineHandle _bakeCopyPipeline{};
		rhi::PipelineHandle _impostorMaskPipeline{};
		rhi::PipelineHandle _impostorResolvePipeline{};
		rhi::PipelineHandle _impostorLegacyPipeline{};
		StaticMeshRenderResource _quad{};
		std::vector<Scatter> _scatters{};
		std::vector<ImpostorAtlas> _atlases{};
		std::vector<uint32_t> _selectedPickingIds{};
		uint32_t _liveCount{ 0 };
		// 焼き込み用の独立シーン(木 1 本を恒等変換で置き、正射影で N² 方向から VisBuffer 経路を回す)。
		std::unique_ptr<MeshFeature> _bakeMeshes{};
		std::unique_ptr<MeshletScene> _bakeScene{};
		std::unique_ptr<MeshletCullPass> _bakeCull{};
		std::unique_ptr<VisBufferPass> _bakeRaster{};
		std::unique_ptr<VisBufferResolvePass> _bakeResolve{};
		ShaderLibrary& _shaders;
		PsoCache& _psoCache;
	};
}
