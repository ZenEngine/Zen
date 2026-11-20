#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderer/FrameGate.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/TerrainCut.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/TerrainGenerationRef.h>
#include <ZnRenderer/TerrainSurfaceComposeRef.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;
	class PsoCache;
	class GpuUploadManager;
	class MaterialShaderCache;

	/** cut 中のノード 1 個(= MeshFeature の通常インスタンス 1 個 + GPU 生成頂点バッファ 1 本)。 */
	struct TerrainActiveNode final
	{
		uint32_t nodeIndex{ kTerrainRenderInvalidNode };
		MeshHandle mesh{};
		rhi::BufferHandle vertexBuffer{}; // 32B ヘッダ + 82,944 × 16B(プールから貸与)
		uint32_t vertexSrv{ 0 };
		uint32_t edgeLodDelta{ 0 };       // 4bit × 4(-X, +X, -Z, +Z)。隣が 1 段粗い辺 = 1(吸着対象)
		float quantBias[3]{};
		float quantStep{ 0.0f };
		uint32_t morphSignature{ 0xFFFFFFFFu }; // 段ごとのモーフ状態(2bit × 段: 0=全 0 / 1=全 1 / 2=混在)。変化 or 混在で再生成
		bool dirty{ true };               // 頂点再生成が必要(新規 / 隣接 LOD 変化 / モーフ状態変化)
		// 地表合成テクスチャ(TerrainSurfaceComposite.md。pool から貸与。3 面の TextureHandle/SRV と初期化済みフラグ)。
		rhi::TextureHandle surfaceAlbedo{};
		rhi::TextureHandle surfaceNormal{};
		rhi::TextureHandle surfaceParams{};
		uint32_t surfaceAlbedoSrv{ 0xFFFFFFFFu };
		uint32_t surfaceNormalSrv{ 0xFFFFFFFFu };
		uint32_t surfaceParamsSrv{ 0xFFFFFFFFu };
		bool surfaceInitialized{ false }; // 合成パスを含むグラフが**実行された**(import の現在状態 = SrvPixel。記録時点では立てない)
		bool surfaceDirty{ true };        // 再合成が必要(新規 / 層テーブル変更 / ID 編集)。カメラには依存しない
	};

	/** 地形インスタンス(TerrainComponent 1 個 = TerrainRenderResource 1 個 + 配置 transform)。 */
	struct TerrainInstance final
	{
		const TerrainRenderResource* terrain{ nullptr }; // 非所有(RenderTerrainSystem が所有)
		TerrainGenerationRef hold{};                     // 使っている世代の保持(ResourceGenerationSwap.md §2.6。空 = 所有者管理)
		Matrix44f transform{ Matrix44f::Identity };      // 地形原点の配置(MVP: 平行移動のみ想定)
		uint32_t pickingId{ 0 };
		float lodDistanceScale{ 1.0f };
		bool selected{ false };
		Vector3f cameraLocal{ 0.0f, 0.0f, 0.0f };       // 直近 UpdateLod のカメラ(地形ローカル。頂点生成 CS のモーフ距離)
		std::vector<TerrainCutNode> cutNodes{};          // TerrainCut 用のノード表(Acquire 時に terrain から写す)
		TerrainCutGrid cutGrid{};
		std::vector<uint32_t> cut{};                     // 現在の cut(nodeIndex 昇順。ヒステリシスの前状態)
		std::vector<TerrainActiveNode> active{};         // 現在の cut(nodeIndex 昇順)
	};
	using TerrainHandle = dod::slot_map_key64<TerrainInstance>;

	/**
	* 地形 feature。**ノード = 通常の meshlet インスタンス**として MeshFeature へ積み、頂点だけを
	* per-node の GPU 生成バッファへ差し替える(MeshInstance::vertexBufferOverrideSrv)。既存の
	* カリング/VisBuffer ラスタ/リゾルブ/シャドウ/ピッキングは無改造で動く(Docs/Design/TerrainResearch.md §5)。
	*
	* - LOD: CPU の quadtree cut(TerrainCut.h の純関数。距離 < ノード辺長 × lodDistanceScale で分割、
	*   併合はヒステリシス付き。隣接 LOD 差 ≤1 を粗い側の追加分割で収束)。cut の差分を MeshFeature の
	*   Acquire/Release で反映する。
	* - 亀裂: 隣が 1 段粗い辺は奇数頂点を隣接 2 頂点の平均へ吸着(cook の 2:1 間引きと対称)。
	* - ジオモーフ(TerrainMorph.h): 頂点は距離に応じて親の表示形状へ連続的に寄る(親も祖父へ寄っている
	*   =連鎖)ので、分割/併合で形が飛ばない。モーフが距離で変わり得るノード(混在)だけ毎フレーム再生成する。
	* - 頂点生成 CS(TerrainVertexGen.slang)は dirty ノードだけ dispatch(位置=ノードローカル m を
	*   16B パックへ量子化。ヘッダは CPU が書く)。
	* - 地表合成(TerrainSurfaceComposite.md): ノードごとに 514² × 3 面の合成テクスチャを pool から貸与し、
	*   surfaceDirty のノードだけ合成 CS(TerrainSurfaceCompose.slang)を dispatch する。段階 A1 = 合成のみ
	*   (リゾルブは従来の毎ピクセル層ブレンド。A2 で合成読みへ切替)。
	* - **フレームグローバル契約**: UpdateLod/AddPasses は同一 frameIndex の再呼び出しを no-op にする
	*   (SkinningFeature と同じ。最初の view だけが cut を動かし CS を積む)。
	*/
	class ZNRENDERER_API TerrainFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"TerrainFeature" };

		TerrainFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
			MaterialShaderCache& materialShaders, MeshFeature& meshFeature);
		~TerrainFeature();
		TerrainFeature(const TerrainFeature&) = delete;
		TerrainFeature& operator=(const TerrainFeature&) = delete;

		/** 保持なしで取得(テスト / 実体の寿命を呼び側が管理する場合)。 */
		[[nodiscard]] TerrainHandle Acquire(const TerrainRenderResource& terrain, const Matrix44f& transform,
			uint32_t pickingId, float lodDistanceScale);
		/**
		* 世代を保持して取得(通常経路 = binder)。hold が空なら無効 handle。インスタンスが生きている間その世代は
		* 破棄されない(Release / ReleaseAllFor で手放す)。
		*/
		[[nodiscard]] TerrainHandle Acquire(TerrainGenerationRef hold, const Matrix44f& transform,
			uint32_t pickingId, float lodDistanceScale);
		void SetTransform(TerrainHandle handle, const Matrix44f& transform);
		void SetLodDistanceScale(TerrainHandle handle, float scale);
		void SetSelected(TerrainHandle handle, bool selected);
		void Release(TerrainHandle handle);
		/**
		* terrain を参照する全インスタンスからノード群(MeshFeature インスタンス・頂点バッファ・地表テクスチャ)を
		* 返し、instance.terrain を null にする(handle は残る)。GPU 実体の retire(hot-reload)前に呼ぶ =
		* 以後この feature は旧実体を読まない。null のインスタンスは UpdateLod/AddPasses で飛ばされ、
		* 呼び側(binder)が新世代で Release → Acquire し直す。
		*/
		void ReleaseAllFor(const TerrainRenderResource& terrain);

		/** cut の更新(MeshFeature への差分)。meshletScene->Update より前・フレームに 1 回。 */
		void UpdateLod(const Vector3f& cameraPos, uint64_t frameIndex);
		/** dirty ノードの頂点生成 CS。フレームで最初のグラフだけが実 dispatch。 */
		void AddPasses(RenderGraph& graph, uint64_t frameIndex);
		/**
		* AddPasses(graph) がそのグラフで**書いた**地表テクスチャ(合成 Albedo / Normal / Params)の import ハンドル。
		* 地形マテリアルのリゾルブは地表を bindless で直読みするので、これを読み手(VisBuffer リゾルブ)が builder.Read で
		* 宣言しないと依存辺が張られない = リゾルブが async compute のとき合成(グラフィックスキュー・UAV)と並走して
		* レイアウト不整合になる(2026-10-06 に GBV で発覚)。別のグラフを渡されたら空。
		*/
		[[nodiscard]] Span<const RGTextureHandle> SurfaceWrites(const RenderGraph& graph) const noexcept
		{
			return &graph == _surfaceWritesGraph ? Span<const RGTextureHandle>{ _surfaceWrites.data(), _surfaceWrites.size() } : Span<const RGTextureHandle>{};
		}

		[[nodiscard]] bool IsEmpty() const noexcept { return _instances.empty(); }
		/**
		* 最初の地形の WorldData 参照(origin は配置 transform の平行移動込み = ワールド)。無ければ IsValid()=false。
		* デバッグビュー(WorldData 熱図)などシーンに 1 枚を仮定する読み手向け。
		*/
		[[nodiscard]] TerrainWorldDataGpu FirstWorldData() const;
		[[nodiscard]] const TerrainInstance* GetInstance(TerrainHandle handle) const { return _instances.get(handle); }
		/**
		* 全インスタンスを走査する(terrain が null の空インスタンスは渡さない)。遠景影(FarTerrainShadowRenderer)が
		* 常駐ノードの高さテクスチャを直接描くために使う。f(const TerrainInstance&)。
		*/
		template<typename TFunc>
		void ForEachInstance(TFunc&& f) const
		{
			for (const TerrainInstance& instance : _instances)
			{
				if (instance.terrain != nullptr)
				{
					f(instance);
				}
			}
		}
		[[nodiscard]] uint32_t ActiveNodeCount() const noexcept { return _activeNodeCount; }

		/** 全インスタンスの全ノードの地表を再合成する(層テーブル/ID マップの変更時)。 */
		void MarkAllSurfacesDirty();
		/** terrain を使うインスタンスの地表を再合成する(層テクスチャが後から使えるようになった / 替わった)。 */
		void MarkSurfacesDirty(const TerrainRenderResource& terrain);
		/**
		* ノードの高さ/ID テクスチャが書き換わった(編集セッション)。cut 中なら頂点再生成 + 地表再合成を予約する。
		* cut 外のノードは次に cut へ入るとき自然に生成される。
		*/
		void MarkNodeDirty(const TerrainRenderResource& terrain, uint32_t nodeIndex);

		/**
		* 表面変位バッファ(ProceduralLandscape.md §3.4 の読み口。雪・草刈り・轍の共通。書き手は本機能の外)。
		* heightSrv = 高さ差分テクスチャ(R16F / R16_SNORM、texels × texels、単位 m)、flagsSrv = 種別 R8(頂点生成は読まない)。
		* 窓 = 中心 (centerX, centerZ)・半幅 extentMeters。座標は地形リソース座標(TerrainRenderResource::Origin 込み。
		* entity の平行移動は含めない)。窓外の頂点は 0。CVar r.Terrain.Displacement = 0 で無効。
		* 窓やテクスチャを変えたら呼び直す(cut 中の全ノードの頂点を次の AddPasses で再生成する)。
		*/
		void SetSurfaceDisplacement(uint32_t heightSrv, uint32_t flagsSrv, uint32_t texels, float centerX, float centerZ, float extentMeters);
		void ClearSurfaceDisplacement();

		/**
		* cut のノード数の目安(これを超える分割は行わない。近いノードから優先して分割する)。
		* ルート数がこれを超える地形でもルートは全て描く(ノードは捨てない)ので、プールはその分だけ伸びる。
		*/
		static constexpr uint32_t kMaxActiveNodes{ 96 };
		/** 併合ヒステリシス(分割済みノードは 距離 < 辺長 × scale × これ まで分割を維持)。TerrainCut.h 参照。 */
		static constexpr float kMergeHysteresis{ 1.1f };

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		/**
		* terrain = 使う世代の GPU 実体の保持(描画側の持ち物への参照。今と違う世代なら、インスタンスを作り直す)。
		* pickingId は作る時にだけ使う。
		*/
		void SetTerrain(TerrainObjectId id, TerrainGenerationRef terrain, const Matrix44f& transform, uint32_t pickingId,
			float lodDistanceScale);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveTerrain(TerrainObjectId id);
		/** 選択の印(無い ID は何もしない。描画物ごとに覚えるので、作り直しても付いたまま)。 */
		void SetTerrainSelected(TerrainObjectId id, bool selected);
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<TerrainObjectId, TSelectableRenderObject<TerrainHandle>> _sceneObjects{};
		[[nodiscard]] TerrainCutParams MakeCutParams(const TerrainInstance& instance) const;
		void ApplyCut(TerrainInstance& instance, const std::vector<uint32_t>& cut);
		void UpdateMorphState(TerrainInstance& instance);
		void AddSurfaceComposePasses(RenderGraph& graph);
		void ReleaseNode(const TerrainRenderResource* terrain, TerrainActiveNode& node);
		/** 地表テーブルの行を書く(cut 入り時のみ: 3 面 SRV + flags 1。GpuUploadManager 経由=同フレームの Flush で反映)。 */
		void WriteSurfaceRow(const TerrainRenderResource& terrain, uint32_t nodeIndex, const TerrainActiveNode& node);
		[[nodiscard]] rhi::BufferHandle AcquireVertexBuffer();
		[[nodiscard]] Matrix44f NodeTransform(const TerrainInstance& instance, uint32_t nodeIndex) const;

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialShaderCache& _materialShaders;
		MeshFeature& _meshFeature;
		rhi::PipelineHandle _vertexGenPipeline{};
		rhi::PipelineHandle _resolvePipeline{};   // 地形 resolve PS(1 バケット)
		rhi::PipelineHandle _legacyPipeline{};    // MeshletPathSupported 用の有効な既定 PSO(レガシー経路は退化三角形)
		dod::slot_map<TerrainInstance> _instances{};
		std::vector<RGTextureHandle> _surfaceWrites{};          // SurfaceWrites()。AddPasses の先頭で空にする
		const RenderGraph* _surfaceWritesGraph{ nullptr };
		std::vector<rhi::BufferHandle> _vertexBufferPool{}; // 空きバッファ
		std::unique_ptr<class TerrainSurfacePool> _surfacePool{};  // 地表合成テクスチャの貸与(Private/Features/TerrainSurfacePool.h)
		rhi::PipelineHandle _surfaceComposePipeline{};
		uint32_t _vertexBuffersCreated{ 0 };
		uint32_t _activeNodeCount{ 0 };
		// 単調ガード(OceanFeature と同じ理由: context ごとの FrameCount 差で等値ガードは view ごとに走り得る)。
		FrameGate _lodGate{};  // フレームに 1 回(FrameGate.h。駆動ビューが消えても次フレームで復帰)
		FrameGate _passGate{};

		/** 表面変位バッファの現在値(SetSurfaceDisplacement)。revision が変わったら全ノードを再生成する。 */
		struct SurfaceDisplacementState final
		{
			uint32_t heightSrv{ 0xFFFFFFFFu };
			uint32_t flagsSrv{ 0xFFFFFFFFu };
			uint32_t texels{ 0 };
			float centerX{ 0.0f };
			float centerZ{ 0.0f };
			float extentMeters{ 0.0f };
			uint64_t revision{ 0 };
		};
		SurfaceDisplacementState _displacement{};
		uint64_t _displacementAppliedRevision{ 0 };
		bool _displacementWasEnabled{ false };
		void MarkAllNodesDirty();
	};
}
