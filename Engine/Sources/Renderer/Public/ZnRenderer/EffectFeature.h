#pragma once
#include <ZnRenderer/WaterShading.h> // WaterDisplacementWindow
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/BoxSphereBound.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class RenderMeshSystem;
	class GpuUploadManager;
	class MaterialSystem;
	class PsoCache;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;
	class StaticMeshRenderResource;
	struct TranslucentLightingInputs; // 粒ごとの照明の資源(Private/Translucency/TranslucentPass.h)

	/** Part 1 つの記述(binder が ResEffect から詰める。Span の中身は Acquire / Rebuild の間だけ有効であればよい)。 */
	struct EffectPartDesc final
	{
		uint32_t capacity{ 0 };
		uint32_t particleBufferBytes{ 0 };
		uint32_t displayBufferBytes{ 0 };
		uint32_t listBufferBytes{ 0 };
		Span<const std::byte> params{};
		Span<const std::byte> updateKernel{};
		Span<const std::byte> initKernel{};
		Span<const std::byte> evaluateKernel{};
		uint32_t displayPosition{ 0xFFFFFFFFu };
		uint32_t displayColor{ 0xFFFFFFFFu };
		uint32_t displaySize{ 0xFFFFFFFFu };
		uint32_t displayRotation{ 0xFFFFFFFFu };
		uint32_t displayVelocity{ 0xFFFFFFFFu };
		uint32_t displaySubUV{ 0xFFFFFFFFu }; // float(フリップブックのコマ番号。Renderer に格子があるときだけ)
		// Ribbon Renderer の並べ替えが読む保存属性 SoA の先頭(無ければ 0xFFFFFFFF)。
		uint32_t storedUniqueId{ 0xFFFFFFFFu };
		uint32_t storedRibbonId{ 0xFFFFFFFFu };
		uint32_t displayLitColor{ 0xFFFFFFFFu }; // float4(粒ごとの照明が書く。Lighting = PerParticle の Renderer があるときだけ)
		// 別 Effect の参照から展開した Part の置き場所(EffectSystem.md §1-1)。直接の Part は単位変換・salt 0・先頭 0。
		Matrix44f placement{ Matrix44f::Identity }; // Part の変換 = インスタンスの変換 × これ
		uint32_t seedSalt{ 0 };                     // 0 以外ならインスタンスの seed に混ぜる
		uint32_t inputBase{ 0 };                    // この Part が読む Input ブロックの先頭(バイト)
	};

	/**
	* Renderer 1 つ = Part の粒(表示 SoA)を読んで描く方法(EffectSystem.md §3-2)。並び = 描画順。
	* Part が粒とシミュレーションを持ち、Renderer は読むだけ(何個あっても粒の数・更新処理は増えない)。
	*/
	struct EffectRendererDesc final
	{
		uint32_t part{ 0 }; // EffectDesc::parts の番号
		uint32_t kind{ 0 }; // 0 = Sprite / 1 = Mesh / 2 = Ribbon / 3 = WaterDisplacement(水面変位バッファへ描く。River.md §11)
		uint32_t lit{ 0 };  // 0 = unlit / 1 = 粒ごと(LitColor を描く)/ 2 = 画素ごと(粒の色 = 反射率)
		float uvTiles{ 1.0f }; // Ribbon: 帯 1 本あたりのテクスチャの繰り返し数
		uint32_t sortByDepth{ 1 }; // 1 = 粒を奥行きで遠い順に描く(Part に 1 つでもあれば Part の粒を並べる)
		uint32_t facing{ 0 }; // 0 = カメラ正対 / 1 = 速度方向
		float softFadeDistance{ 0.25f }; // m。0 = しない
		// SubUV フリップブック(1×1 = しない)。コマ番号は Part の表示属性 SubUVIndex(displaySubUV)。
		uint32_t subUVColumns{ 1 };
		uint32_t subUVRows{ 1 };
		float sizeScale{ 1.0f }; // 表示属性 Size に掛ける(Mesh は Size.x × これ = 一様スケール)
		float waterFoam{ 0.0f }; // kind = 3: 粒ごとの泡の濃度 φ(× Color.a。負 = 泡を消す)
		// マテリアル(binder が解決して入れる。無効 = 組み込み)。解決が遅れたら SetRendererMaterial で後から入れる。
		// kind に合う PSO(Sprite = ParticleSprite / Mesh = ParticleMesh)を binder が選んで渡す。
		rhi::PipelineHandle materialPipeline{};
		uint32_t materialParamOffset{ 0 };
		// マテリアルが DOF / モーションブラーの後に合成する(Composite After DOF。TranslucencyPass.md §10)。materialPipeline は
		// 分離半透明の層用のブレンドで作られており、packet は TranslucentAfterDof リストへ unjittered の b1 で出す。
		bool materialAfterDof{ false };
		// Mesh Renderer(kind = 1): indexed draw 引数の枠(Part 内 0..3)と、binder が SetRendererMesh で入れるメッシュの GPU 実体。
		uint32_t drawSlot{ 0 };
		uint32_t meshVertexSrv{ 0xFFFFFFFFu };
		rhi::GpuVirtualAddress meshIndexBuffer{ 0 };
		uint64_t meshIndexBytes{ 0 };
		rhi::IndexFormat meshIndexFormat{ rhi::IndexFormat::Uint32 };
		uint32_t meshIndexCount{ 0 }; // 0 = メッシュ未解決 = 描かない
	};

	/** Effect の記述(cook 産物の中身。Renderer は Res* を知らない)。 */
	struct EffectDesc final
	{
		Span<const EffectPartDesc> parts{};
		Span<const EffectRendererDesc> renderers{}; // 並び = 描画順。part が範囲外のものは無視する
		uint32_t inputBlockBytes{ 16 };
		Span<const std::byte> inputDefaults{}; // Input 領域の初期内容(inputBlockBytes 以下。参照の Input ブロックを含む)
		Vector3f boundsMin{ -1.0f, -1.0f, -1.0f };
		Vector3f boundsMax{ 1.0f, 1.0f, 1.0f };
		uint32_t channelCount{ 0 };    // Channel(EffectSystem.md §4)。0 = 使わない
		uint32_t channelCapacity{ 0 };
		uint32_t maxGeneration{ 4 };
	};

	/** インスタンスの毎フレーム状態(binder が変更時に送る)。 */
	struct EffectInstanceState final
	{
		Matrix44f localToWorld{ Matrix44f::Identity };
		uint32_t seed{ 1 };
		bool playing{ true };
	};

	/** Part 1 つの統計(GPU から読み戻した値。数フレーム遅れ)。 */
	struct EffectPartStats final
	{
		uint32_t capacity{ 0 };
		uint32_t alive{ 0 };
		uint32_t dead{ 0 };
		uint32_t spawned{ 0 };    // そのフレームに生まれた数
		uint32_t nanCount{ 0 };   // 位置が NaN / Inf の粒
		bool hasBounds{ false };  // 有限な位置の粒が 1 つ以上ある
		Vector3f boundsMin{};
		Vector3f boundsMax{};
	};

	/** Channel 1 本の統計(そのフレームに書かれた分)。 */
	struct EffectChannelStats final
	{
		uint32_t written{ 0 };             // 書こうとした件数(容量を超えた分を含む)
		uint32_t overflow{ 0 };            // 容量超過で捨てた件数
		uint32_t droppedByGeneration{ 0 }; // 連鎖の深さの上限で捨てた件数
	};

	/** インスタンス 1 つの統計。step = そのインスタンスの何回目のシミュレーションか(0 始まり)。 */
	struct EffectStats final
	{
		uint64_t instance{ 0 };
		uint32_t step{ 0 };
		float time{ 0.0f };
		std::vector<EffectPartStats> parts{};
		std::vector<EffectChannelStats> channels{};
	};

	/**
	* 粒のスナップショット(属性スプレッドシート用。EffectSystem.md §6)。Part ごとに GPU のバッファをそのまま読み戻す
	* (属性の配置は cook が決めたもので Renderer は知らない。読み解くのはエディタ)。
	*/
	struct EffectPartSnapshot final
	{
		uint32_t capacity{ 0 };
		uint32_t alive{ 0 };
		std::vector<uint32_t> slots{};      // 表示順 i の粒が保存属性 SoA のどこにいるか(alive 個)
		std::vector<std::byte> particles{}; // 保存属性 SoA(Birth + State。粒 slots[i] の属性)
		std::vector<std::byte> display{};   // 表示 SoA(i 番目 = 表示順 i の粒)
		// 奥行きソートの結果(Part が並べているときだけ。先頭 alive 個)。描く順 k の粒 = 表示順 sortedIndices[k]、鍵 = ~奥行き。
		std::vector<uint32_t> sortedKeys{};
		std::vector<uint32_t> sortedIndices{};
	};

	/** インスタンス 1 つのスナップショット。step / time は読み戻した時点のシミュレーション。 */
	struct EffectSnapshot final
	{
		uint64_t instance{ 0 };
		uint32_t step{ 0 };
		float time{ 0.0f };
		std::vector<EffectPartSnapshot> parts{};
	};

	struct EffectEntry;
	using EffectHandle = dod::slot_map_key64<std::unique_ptr<EffectEntry>>;

	// ---- エフェクトのコマンド(EffectFeature::SetEffect)が運ぶ値。所有データだけを持つ ----

	/** Part 1 つの定義。desc の Span は使わない(適用側が、下の所有バッファを指すように張り直す)。 */
	struct EffectPartState final
	{
		EffectPartDesc desc{};
		std::vector<std::byte> params{};
		std::vector<std::byte> updateKernel{};
		std::vector<std::byte> initKernel{};
		std::vector<std::byte> evaluateKernel{};
	};

	/** エフェクトの定義(資産の中身の所有コピー。作る時と、資産が差し替わった時にだけ送る)。 */
	struct EffectDefinitionState final
	{
		std::vector<EffectPartState> parts{};
		std::vector<EffectRendererDesc> renderers{};
		std::vector<std::byte> inputDefaults{};
		uint32_t inputBlockBytes{ 16 };
		Vector3f boundsMin{ -1.0f, -1.0f, -1.0f };
		Vector3f boundsMax{ 1.0f, 1.0f, 1.0f };
		uint32_t channelCount{ 0 };
		uint32_t channelCapacity{ 0 };
		uint32_t maxGeneration{ 4 };
	};

	/** Renderer のマテリアル(解決済みの値。pipeline が無効 = 組み込みスプライト)。 */
	struct EffectRendererMaterialState final
	{
		uint32_t renderer{ 0 };
		rhi::PipelineHandle pipeline{};
		uint32_t paramOffset{ 0 };
		bool afterDof{ false };
	};

	/** Mesh Renderer のメッシュ(キーで指す。適用側が RenderMeshSystem から引く。準備済みの物だけを送る)。 */
	struct EffectRendererMeshState final
	{
		uint32_t renderer{ 0 };
		RenderAssetKey mesh{};
	};

	/** Input 領域の 16B スロット 1 つへの書き込み。 */
	struct EffectInputWrite final
	{
		uint32_t offset{ 0 };
		float value[4]{};
	};

	/**
	* エフェクト 1 件の状態。hasDefinition = 作る / 作り直す(最初から再生)。無ければ instance だけ更新する。
	* materials / meshes / inputs は、変わった分だけ(定義の適用の後に、この順で書く)。
	*/
	struct EffectState final
	{
		EffectObjectId object{};
		EffectInstanceState instance{};
		bool hasDefinition{ false };
		EffectDefinitionState definition{};
		std::vector<EffectRendererMaterialState> materials{};
		std::vector<EffectRendererMeshState> meshes{};
		std::vector<EffectInputWrite> inputs{};
	};

	/**
	* GPU パーティクルのエフェクト(Docs/Design/EffectSystem.md §3)。
	* - Acquire で GPU 実体(Part ごとの保存属性 / 表示 / リスト / 引数バッファ、パラメータと Input の読み取り専用バッファ、PSO)を作る。
	* - AddSimulationPasses(1 フレーム 1 回)で Spawn → Update → Init → Finalize → Evaluate を積み、最後に
	*   「描画で読む状態へ遷移させるだけのパス」を置く(半透明パスはこれらのバッファを宣言しないため。§3-1 / TranslucencyPass.md §6)。
	* - CollectDrawPackets で Part ごとに DrawIndirect を Translucent リストへ出す。
	*/
	class ZNRENDERER_API EffectFeature final : public IRenderFeature
	{
	public:
		static constexpr const char8_t* kFeatureName{ u8"EffectFeature" };

		EffectFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache);
		~EffectFeature() override;

		EffectFeature(const EffectFeature&) = delete;
		EffectFeature& operator=(const EffectFeature&) = delete;

		[[nodiscard]] EffectHandle Acquire(const EffectDesc& desc, const EffectInstanceState& state);
		/** 資産が差し替わった(ホットリロード)とき: GPU 実体を作り直して最初から再生する。 */
		void Rebuild(EffectHandle handle, const EffectDesc& desc);
		void UpdateState(EffectHandle handle, const EffectInstanceState& state);
		/** Input 領域の 16B スロット 1 つを書く(offset は cook が決めた位置)。 */
		void SetInput(EffectHandle handle, uint32_t offset, const float (&value)[4]);
		/**
		* Renderer をマテリアルで描く(ParticleSprite PSO + パラメータブロック)。無効 PSO で組み込みスプライトへ戻す。
		* シミュレーションは作り直さない(マテリアルの解決が資産のロードより遅れても再生は続く)。rendererIndex = EffectDesc::renderers の番号。
		* afterDof = マテリアルが DOF / モーションブラーの後に合成する(pipeline は層用のブレンド = TranslucentAfterDof リストへ出す)。
		*/
		void SetRendererMaterial(EffectHandle handle, uint32_t rendererIndex, rhi::PipelineHandle pipeline, uint32_t paramOffset,
			bool afterDof = false);

		/** 水面変位の Renderer(kind = 3)を持つ Effect が 1 つでも描かれているか(River.md §11)。 */
		[[nodiscard]] bool HasWaterDisplacement() const noexcept;
		/**
		* 水面変位パーティクル(kind = 3)を target(R16F・window の世界 XZ)へ加算で描く。target は毎回 0 で消してから描く。
		* シミュレーションの後(EffectNode)に呼ぶ = 粒は描画用の状態に揃っている。水のシェーダは次のフレームにこれを読む。
		* facing = 形(0 盛り上がり / 1 輪)、sizeScale = 半径の倍率、uvTiles = 振幅の倍率(m)、waterFoam = 泡の濃度。
		* target は R16G16F(R = 高さ m / G = 泡の濃度)。
		*/
		void AddWaterDisplacementPass(RenderGraph& graph, RGTextureHandle target, const WaterDisplacementWindow& window);

		/**
		* Mesh Renderer のメッシュ(GPU 実体)を入れる(nullptr = 外す = 描かない)。全サブメッシュを 1 draw で描く
		* (マテリアルは Renderer の 1 つ)。シミュレーションは作り直さない。
		*/
		void SetRendererMesh(EffectHandle handle, uint32_t rendererIndex, const StaticMeshRenderResource* mesh);

		/**
		* 描かない Part(index = EffectDesc::parts の番号。1 = 隠す。このフィーチャの全インスタンス)。プレビューの Hide / Solo 用 =
		* 保存されない作業状態で、シミュレーションと Channel への出力は続く。空 = 全部描く。
		*/
		void SetHiddenParts(Span<const uint8_t> hidden);

		/** マテリアルのパラメータバッファ(粒をマテリアルで描くときの b0)。RenderScene が結ぶ。 */
		void SetMaterialSystem(const MaterialSystem* materials) noexcept { _materials = materials; }

		/** 無効ハンドルは no-op(冪等)。 */
		void Release(EffectHandle handle);

		/**
		* シミュレーションを積む。device のフレーム番号で 1 フレーム 1 回に絞る(view が増えても 1 回)。
		* sceneDepth は深度衝突用(無効ハンドルなら衝突しない)。
		*/
		void AddSimulationPasses(RenderGraph& graph, const RenderView& view, RGTextureHandle sceneDepth, uint64_t frameIndex,
			const TranslucentLightingInputs* lighting = nullptr);

		/**
		* view の露出の取得元(自動露出の常駐状態バッファ SRV と Manual 値)。スプライトの色は表示基準なので露出で割り戻す。
		* 描画パケットは収集段(このノードより前)で作るので、記録した値は次フレームから効く(状態バッファは常駐 = SRV は不変)。
		*/
		void SetViewExposure(uint64_t viewId, uint32_t exposureStateSrv, float manualExposure);

		void CollectDrawPackets(RenderView& view) override;

		/**
		* 画面に描かれる Effect(シミュレーション済みで、描く Renderer が 1 つ以上ある)の世界の境界箱を足す
		* (EffectDesc の境界箱 × localToWorld の 8 隅を包む箱)。影の受光面の印(r.Shadow.Meshlet.Occlusion 2。粒は深度に無い
		* 受光面。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。境界箱は作者が決めた値 = 粒がはみ出せば印も漏れる。
		*/
		void CollectWorldBounds(std::vector<BoxSphereBounds>& out) const;

		[[nodiscard]] uint32_t InstanceCount() const noexcept;

		/**
		* 統計の読み戻し(effect.simulate / 指標表示用)。有効な間だけ毎フレーム GPU → CPU のコピーを積む。
		* 結果は MaxFramesInFlight フレーム後に届く。CollectStats は各インスタンスの「届いた最新」を返す。
		*/
		void SetStatsEnabled(bool enabled) noexcept { _statsEnabled = enabled; }
		void CollectStats(std::vector<EffectStats>& out) const;

		/**
		* シミュレーションを止める(このフィーチャの全インスタンス。描画は最後の状態のまま続く)。プレビューの一時停止用 =
		* 止めている間は時刻も乱数のフレーム番号も進まないので、再開すると続きから同じように動く。
		*/
		void SetSimulationPaused(bool paused) noexcept { _paused = paused; }
		[[nodiscard]] bool IsSimulationPaused() const noexcept { return _paused; }

		/**
		* 次のフレームで全インスタンスの粒(リスト・保存属性・表示)を読み戻す(属性スプレッドシート用)。
		* 結果は MaxFramesInFlight フレーム後に TakeSnapshots で取り出せる。止めている間も読み戻せる。
		*/
		void RequestSnapshot() noexcept { _snapshotRequested = true; }
		void TakeSnapshots(std::vector<EffectSnapshot>& out);

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		void SetEffect(EffectState state);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveEffect(EffectObjectId id);
		/** 資産の表(非所有。SetEffect が Mesh Renderer のメッシュをキーから引く)。RenderScene が作る時に渡す。 */
		void SetMeshSystem(const RenderMeshSystem* meshSystem) noexcept { _meshSystem = meshSystem; }
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<EffectObjectId, EffectHandle> _sceneObjects{};
		void CreateGpu(EffectEntry& entry, const EffectDesc& desc);
		void DestroyGpu(EffectEntry& entry);
		void PollStats(EffectEntry& entry, uint64_t frameIndex);
		void PollSnapshot(EffectEntry& entry, uint64_t frameIndex);
		/** スナップショットの読み戻しバッファを用意する(Part の配置が変われば作り直す)。大きすぎれば false。 */
		[[nodiscard]] bool EnsureSnapshotBuffer(EffectEntry& entry);

		rhi::Device& _device;
		const MaterialSystem* _materials{ nullptr };
		const RenderMeshSystem* _meshSystem{ nullptr };
		GpuUploadManager& _uploads;
		PsoCache& _psoCache;
		rhi::PipelineHandle _resetPipeline{};
		rhi::PipelineHandle _spawnPipeline{};
		rhi::PipelineHandle _finalizePipeline{};
		rhi::PipelineHandle _channelBeginPipeline{};
		rhi::PipelineHandle _spritePipeline{};
		rhi::PipelineHandle _meshPipeline{}; // 組み込みの Mesh Renderer(Material が無いとき)
		rhi::PipelineHandle _ribbonPipeline{}; // 組み込みの Ribbon Renderer
		rhi::PipelineHandle _waterDisplacementPipeline{}; // 水面変位パーティクル(kind = 3。R16F へ加算)
		rhi::PipelineHandle _ribbonSortPipeline{}; // 帯ごとの出生順に並べる(Part に Ribbon があるとき)
		rhi::PipelineHandle _lightPipeline{}; // 粒ごとの照明(LitColor を書く)
		rhi::PipelineHandle _sortKeysPipeline{};   // 奥行きソート: 鍵
		rhi::PipelineHandle _sortLocalPipeline{};  // 奥行きソート: ブロック内(groupshared)
		rhi::PipelineHandle _sortGlobalPipeline{}; // 奥行きソート: 大域の段
		std::vector<uint8_t> _hiddenParts{};
		dod::slot_map<std::unique_ptr<EffectEntry>> _entries{};
		uint64_t _simulatedFrame{ 0 };  // frameIndex + 1(0 = 未実施)
		double _lastTimeSeconds{ -1.0 };
		uint32_t _frameCounter{ 0 };
		struct ViewExposure final
		{
			uint64_t viewId{ 0 };
			uint32_t stateSrv{ 0xFFFFFFFFu };
			float manual{ 1.0f };
		};
		std::vector<ViewExposure> _viewExposures{};
		bool _statsEnabled{ false };
		bool _paused{ false };
		bool _snapshotRequested{ false };
	};
}
