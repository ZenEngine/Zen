#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/OceanCut.h>
#include <ZnRenderer/FrameGate.h>
#include <ZnRenderer/OceanSimulation.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Math/Frustum.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstddef>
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
	class MaterialSystem;

	/** 海洋の見た目/シミュレーション設定(OceanComponent → RenderSceneBinder → ここ)。 */
	struct OceanSettings final
	{
		OceanSimulationSettings simulation{};
		float lodDistanceScale{ 1.0f };
		float deepColor[3]{ 0.005f, 0.03f, 0.06f };
		float roughness{ 0.05f };
		float foamRoughness{ 0.6f };
		/** SingleLayerWater マテリアル(MaterialBindingCache の結線を binder が流用)。
		* waterPipeline 無効 = 組み込み既定水面(Passes/OceanForward.slang)。変化点で全ノード再取得。 */
		rhi::PipelineHandle waterPipeline{};
		uint32_t waterMaterialParamOffset{ 0xFFFFFFFFu };

		[[nodiscard]] bool operator==(const OceanSettings&) const noexcept = default;
	};

	/** cut 中のノード 1 個(= MeshFeature の通常インスタンス 1 個 + VB プールスロット 1 個)。 */
	struct OceanActiveNode final
	{
		OceanNodeKey key{};
		MeshHandle mesh{};
		uint32_t slot{ 0xFFFFFFFFu };  // VB プールスロット(スロット別パラメータブロック / スロット表の index)
		uint32_t edgeLodDelta{ 0 };    // 辺の LOD 差 nibble(ComputeOceanEdgeLodDelta)
		uint32_t cornerLodDelta{ 0 };  // 角の LOD 差 nibble(ComputeOceanCornerLodDelta。斜めの粗いノード込み)
		float quantBias[3]{};
		float quantStep{ 0.0f };
		float boundsLocal[4]{};        // meshlet カリング球(center xyz, radius)。velocity の ping-pong 差し替え時も渡す
	};

	/** 海洋インスタンス(1 世界 1 個。2 個目の Acquire は拒否)。 */
	struct OceanInstance final
	{
		OceanSettings settings{};
		Matrix44f transform{ Matrix44f::Identity }; // Y だけ海面高度に使う(XZ/回転/スケールは無視)
		uint32_t pickingId{ 0 };
		bool selected{ false };
		std::vector<OceanActiveNode> active{};      // 現在の cut(OceanNodeKey::Packed 昇順)
	};
	using OceanHandle = dod::slot_map_key64<OceanInstance>;

	/** GPU 側の設定ヘッダ(304B。ZnShaders.Shading.OceanShading の OceanShadingHeader と 1:1)。 */
	struct OceanParamsHeaderGpu final
	{
		uint32_t derivsSrv0;
		uint32_t derivsSrv1;
		uint32_t derivsSrv2;
		uint32_t foamSrv;
		uint32_t displacementSrv0;
		uint32_t displacementSrv1;
		uint32_t displacementSrv2;
		uint32_t debugView;      // 0 通常 / 1 変位 / 2 foam
		float invPatch0;
		float invPatch1;
		float invPatch2;
		float patch0;
		float deepColorR;
		float deepColorG;
		float deepColorB;
		float roughness;
		float foamRoughness;
		float simResolution;     // N(PS が読んだ mip の復元 = 傾き分散表の引き)
		uint32_t slotCount;
		float oceanY;
		// ---- forward(半透明)用。0xFFFFFFFF = 無効(各機能がフォールバック)----
		uint32_t sceneColorCopySrv;
		uint32_t sceneDepthCopySrv;
		uint32_t dirLightBufferSrv;
		uint32_t dirLightCount;
		uint32_t skyShSrv;
		uint32_t prefilteredEnvSrv;
		uint32_t envBrdfLutSrv;
		uint32_t prefilteredMipCount;
		float cameraNear;
		float refractionStrength;
		float absorptionScale;
		float sssStrength;
		uint32_t materialParamOffset; // SingleLayerWater マテリアルのパラメータブロック(0xFFFFFFFF = 組み込み既定)
		float sunTransmittance[3];    // 太陽方向の大気透過率(CPU 積分。大気なし = 1)
		// ---- foam クリップマップ(ワールド固定窓。窓外は合成 Jacobian の瞬時値へフォールバック)----
		float foamOriginX;
		float foamOriginZ;
		float foamCoverage;
		float foamInvCoverage;
		float foamThreshold;
		float foamSoftness;
		float foamInvHeightBound;
		uint32_t foamValid;
		// ---- 正射影ビューの線形 reverse-Z 復元(viewZ = orthoFar - depth·orthoRange。range ≤ 0 = 透視)----
		float orthoFar;
		float orthoRange;
		uint32_t fogVolumeSrv;   // Volumetric Fog の積分済みボリューム(永続 3D。0xFFFFFFFF = フォグなし)
		float fogMaxDistance;
		// ---- カスケード 3(うねり)+ 風向(異方性 roughness の接線枝)----
		uint32_t derivsSrv3;
		uint32_t displacementSrv3;
		float invPatch3;
		float windDirX;
		float windDirZ;
		float simResolution3;    // カスケード 3(うねり)の N(N/4。PS の mip 復元用)
		float foamSharpen;       // 泡の発生式の指数(OceanSimulation::kFoamSharpen。蓄積 CS と同値)
		float foamCrestBias;     // 泡の crest 重みの下駄(OceanSimulation::kFoamCrestBias。蓄積 CS と同値)
		// ---- 未解像傾き分散表(カスケード c の mip m。index = c*10 + m。4 カスケード×10 = 40 → float4×10)。
		//      along = 風向の枝 / across = 直交(鏡面の異方性 GGX へ)----
		float slopeResidualAlong[40];
		float slopeResidualAcross[40];
	};
	static_assert(sizeof(OceanParamsHeaderGpu) == 544);
	// Slang OceanShadingHeader とのバイト一致(並び替えを sizeof だけでは検出できない)。
	static_assert(offsetof(OceanParamsHeaderGpu, oceanY) == 76);
	static_assert(offsetof(OceanParamsHeaderGpu, materialParamOffset) == 128);
	static_assert(offsetof(OceanParamsHeaderGpu, sunTransmittance) == 132);
	static_assert(offsetof(OceanParamsHeaderGpu, foamOriginX) == 144);
	static_assert(offsetof(OceanParamsHeaderGpu, orthoFar) == 176);
	static_assert(offsetof(OceanParamsHeaderGpu, derivsSrv3) == 192);
	static_assert(offsetof(OceanParamsHeaderGpu, slopeResidualAlong) == 224);
	static_assert(offsetof(OceanParamsHeaderGpu, slopeResidualAcross) == 384);

	/** 半透明 forward の外部入力(RenderPipeline が毎フレーム供給。SRV は永続 = packet 確定後も安定)。 */
	struct OceanForwardInputs final
	{
		uint32_t sceneColorCopySrv{ 0xFFFFFFFFu };
		uint32_t sceneDepthCopySrv{ 0xFFFFFFFFu };
		uint32_t dirLightBufferSrv{ 0xFFFFFFFFu };
		uint32_t dirLightCount{ 0 };
		uint32_t skyShSrv{ 0xFFFFFFFFu };
		uint32_t prefilteredEnvSrv{ 0xFFFFFFFFu };
		uint32_t envBrdfLutSrv{ 0xFFFFFFFFu };
		uint32_t prefilteredMipCount{ 1 };
		float cameraNear{ 0.1f };
		float sunTransmittance[3]{ 1.0f, 1.0f, 1.0f }; // 太陽方向の大気透過率(スカイ大気が無ければ 1)
		float orthoFar{ 0.0f };   // 正射影ビュー: viewZ = orthoFar - depth·orthoRange(orthoRange ≤ 0 = 透視)
		float orthoRange{ 0.0f };
		uint32_t fogVolumeSrv{ 0xFFFFFFFFu }; // Volumetric Fog の積分済みボリューム(無効 = フォグなし)
		float fogMaxDistance{ 0.0f };
	};

	/** スロット表要素(16B。OceanSlotGpu と 1:1)。 */
	struct OceanSlotGpu final
	{
		float originX;
		float originZ;
		float size;
		float _pad;
	};
	static_assert(sizeof(OceanSlotGpu) == 16);

	/** スロット別パラメータブロック(32B。OceanSlotParams と 1:1。MaterialSystem に 1 回だけ登録)。
	* magic は誤バインド検出(水マテリアルを通常メッシュへ貼った場合に PS が診断マゼンタへ倒れる)。 */
	struct OceanSlotParamsGpu final
	{
		uint32_t slot;
		uint32_t paramsSrv;
		uint32_t magic;               // kOceanSlotMagic('OCEA')
		uint32_t _pad[5];
	};
	static_assert(sizeof(OceanSlotParamsGpu) == 32);

	/**
	* FFT 海洋 feature(TerrainFeature 同型。Docs/Design/Ocean.md §3)。**ノード = 通常の meshlet インスタンス**
	* として MeshFeature へ積み、頂点だけを per-node の GPU 生成バッファへ差し替える。
	* - cut: カメラ追従の四分木(OceanCut.h。root = 最粗 LOD 3×3、予算 kMaxActiveNodes)。
	* - 毎フレーム: OceanSimulation(FFT)→ **全 active ノードの頂点生成 CS**(海は常に動くので dirty 概念なし)。
	* - 単調フレーム契約: UpdateLod/AddPasses は frameIndex ≤ 前回 を no-op(最大カウンタ=メインビューだけが駆動)。
	* - 表示保証は r.VisBuffer 1 のみ(レガシー G-Buffer は既定 PSO の外見)。RT は override をスキップ。
	*/
	class ZNRENDERER_API OceanFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"OceanFeature" };

		/** ノード予算。restricted quadtree の cut は実効 lodDistanceScale に対して段階的に増える(10 段・予算なしの実測
		* 2026-09-16: s 0.5〜0.75 = 117 / 1.0 = 225 / 1.25 = 321 / 1.5 = 417 / 2.0 = 516 / 2.5 = 780)。既定密度 16px は
		* 1080p/60° で s ≈ 0.91(117 ノード・96 万三角形)= 頭打ちしない(OceanFeatureTest.DefaultScreenDensityKeepsCutWithinBudget)。
		* 4K(s ≈ 1.83)は予算で頭打ち(LOD0 の到達距離が縮むだけで穴は出ない)。VB プール ≈ 83KB/slot(64² quad)× 384 ≈ 32MB。 */
		static constexpr uint32_t kMaxActiveNodes{ 384 };
		/** LOD 段数(root = 最終段 = LOD0 辺長 × 2^(kLodCount-1) = patchLength × 128。10 段 = root 32km、3×3 被覆 96km)。
		* 頂点生成の mip = max(lod, log2(距離/(lod0Size·lodScale)))+ log2(頂点間隔(lod0)·N/L)(連続 LOD。共有辺は常に一致)。 */
		static constexpr uint32_t kLodCount{ 10 };
		/** VB スロット総数 = cut 予算 + 水平線スカート 1 枚。 */
		static constexpr uint32_t kSlotCapacity{ kMaxActiveNodes + 1 };
		/** velocity(TAA motion vector)を出す最大 LOD。近景ほど波のピクセル移動量が大きい。
		* 対象ノードは VB を ping-pong(前フレーム頂点を velocity MS が読む)= スロット +1.33MB。 */
		static constexpr uint32_t kVelocityLodMax{ 4 }; // LOD0 = patchLength/4 なので LOD4 = patchLength×4(旧 LOD2 と同距離)
		/** ping-pong 用 2 枚目バッファを持てるスロット数の上限(64² quad で ≈ +11MB)。 */
		static constexpr uint32_t kMaxVelocitySlots{ 128 };
		/** 水平線スカートの辺長 = root 辺長 × この倍率(patchLength × 8192 ≈ 2097km。root 辺長スナップでカメラ追従)。 */
		static constexpr float kSkirtRootMultiple{ 64.0f };
		/**
		* ノードの格子分割(1 辺のパッチ数。1 パッチ = 8×8 quad)。8 = 64 quad/辺 = 64 meshlet = 5,184 頂点 / 8,192 三角形。
		* **全 LOD 同じ格子**で、画面上の密度は cut の分割距離(実効 lodDistanceScale = 画面密度 r.Ocean.MeshPixelsPerQuad)
		* で決める = 共有境界は常に 2:1(OceanVertexGen.slang の吸着規則がそのまま成立)。近景の頂点間隔は
		* kLod0QuadsPerPatchLength で固定(LOD0 辺長 = patchLength × 64/256)なので、格子を粗くしても近景の細かさは変わらない。
		* 旧 32(256 quad/辺)は全 LOD で 1 quad ≈ 2〜3px = 定常 1,600 万三角形だった(2026-09-16 変更)。
		*/
		static constexpr uint32_t kNodePatchesPerSide{ 8 };
		static constexpr uint32_t kNodeQuadsPerSide{ kNodePatchesPerSide * 8 };
		static constexpr uint32_t kNodeVertexCount{ kNodePatchesPerSide * kNodePatchesPerSide * 81 };
		/** LOD0 の頂点間隔 = patchLength / この値(最細カスケードの N=256 テクセルと一致)。LOD0 辺長 = patchLength × kNodeQuadsPerSide / この値。 */
		static constexpr uint32_t kLod0QuadsPerPatchLength{ 256 };
		/**
		* 水平線スカートの格子分割。スカートは最終 mip(2×2 平均 ≈ 0)で生成する **平坦な板** なので、
		* 細かさは要らない(4 = 16 meshlet / 2,048 三角形)。
		* 頂点は 65,536m 間隔になるが、Y は量子化で 0 に落ちるため板としての形は変わらない。
		*/
		static constexpr uint32_t kSkirtPatchesPerSide{ 4 };
		static constexpr uint32_t kSkirtQuadsPerSide{ kSkirtPatchesPerSide * 8 };

		OceanFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
			MaterialShaderCache& materialShaders, MaterialSystem& materials, MeshFeature& meshFeature);
		~OceanFeature();
		OceanFeature(const OceanFeature&) = delete;
		OceanFeature& operator=(const OceanFeature&) = delete;

		/** 1 世界 1 個。既にあれば無効 handle を返す(warning)。 */
		[[nodiscard]] OceanHandle Acquire(const OceanSettings& settings, const Matrix44f& transform, uint32_t pickingId);
		void SetSettings(OceanHandle handle, const OceanSettings& settings);
		void SetTransform(OceanHandle handle, const Matrix44f& transform);
		void SetSelected(OceanHandle handle, bool selected);
		void Release(OceanHandle handle);

		/** cut を駆動するカメラ(パースペクティブ view のみが呼ぶ。sticky = ortho ペインしか描かないフレームは前回値)。 */
		void SetCameraHint(const Vector3f& cameraPos) noexcept { _cameraHint = cameraPos; _hasCameraHint = true; }
		/**
		* メッシュの画面密度(パースペクティブ view のみが呼ぶ。sticky)。viewPixelScale = ビューポート高さ/2 × 射影 m11
		* (= 1/tan(fovY/2))、targetPixelsPerQuad = r.Ocean.MeshPixelsPerQuad。定常 cut のノードは最近点距離 ≈ 辺長 × s
		* なので 1 quad の投影 ≈ viewPixelScale / (kNodeQuadsPerSide · s) px。これが目標になる s をコンポーネントの
		* lodDistanceScale に掛ける(ScreenDensityLodScale)= 解像度/FOV が変わっても同じ見た目の密度。
		*/
		void SetScreenDensity(const float viewPixelScale, const float targetPixelsPerQuad) noexcept
		{
			_viewPixelScale = viewPixelScale;
			_targetPixelsPerQuad = targetPixelsPerQuad;
		}
		/** 画面密度から決まる lodDistanceScale の倍率(入力が無効 = 1 = コンポーネント値そのまま)。 */
		[[nodiscard]] static float ScreenDensityLodScale(const float viewPixelScale, const float targetPixelsPerQuad) noexcept
		{
			return (viewPixelScale > 0.0f && targetPixelsPerQuad > 0.0f)
				? viewPixelScale / (static_cast<float>(kNodeQuadsPerSide) * targetPixelsPerQuad)
				: 1.0f;
		}
		/**
		* このフレームに水面を描く view の錐台を登録する(頂点生成のカリング用。全 view の **union**)。
		* 頂点生成はフレームで最初のグラフが積むので、そのとき未登録の view(後続ペイン)を取りこぼさないよう
		* **前フレームの錐台集合も合わせて**判定する(カメラのジャンプは今フレームの錐台が拾う)。
		* 1 つも登録がないフレームは全ノードを生成する(テスト/従来互換)。
		*/
		void AddViewFrustum(uint64_t frameIndex, const Frustum& frustum);
		/**
		* 品質段階(r.Ocean.Quality): 0 = Low(N ≤ 128・遠景ノード 4 フレームに 1 回)/ 1 = Medium(N ≤ 256・2 フレームに 1 回)/
		* 2 = High(コンポーネント値・毎フレーム)。遠景 = LOD ≥ kFarUpdateLod(サブピクセルの動きなので間引きが見えない)。
		* 遠景は**全ノードが同じフレーム(世代)**に更新し、遠景と頂点を共有する細かいノードはその頂点を世代の値のまま凍結する
		* = 共有辺が別時刻の波にならない(AddPasses)。
		*/
		void SetQuality(uint32_t quality);
		[[nodiscard]] uint32_t Quality() const noexcept { return _quality; }
		/** 直近の AddPasses で頂点生成 CS を積んだノード数(カリング/間引き後。スカートは含まない)。GPU 予算の回帰試験用。 */
		[[nodiscard]] uint32_t GeneratedNodeCount() const noexcept { return _generatedNodeCount; }
		/** ノードの頂点バッファのうち最後に頂点生成が書いた側(ping-pong)。共有境界の一致を読み戻して検証する試験用。 */
		[[nodiscard]] rhi::BufferHandle LatestNodeVertexBuffer(const OceanActiveNode& node) const;
		/** LOD のノード辺長(m)。LOD0 辺長 = patchLength を量子化格子へ揃えた値(NodeUnitSize)× 2^lod。 */
		[[nodiscard]] float NodeSizeMeters(uint32_t lod) const noexcept;
		/** 遠景間引きの対象 LOD(この LOD 以上は品質に応じて更新間隔を空ける = 世代単位)。 */
		static constexpr uint32_t kFarUpdateLod{ 6 }; // LOD6 = patchLength×16(旧 LOD4 と同距離)
		/** cut の更新(MeshFeature への差分)。meshletScene->Update より前・フレームに 1 回。カメラは SetCameraHint。 */
		void UpdateLod(uint64_t frameIndex);
		/** FFT + 全 active ノードの頂点生成 CS はフレームで最初のグラフだけ。設定ヘッダ(forward 入力 =
		* シーンコピー/near 等のビュー依存値を含む)は**グラフごと**に upload する = 複数ペインが各自のコピーを読む。 */
		void AddPasses(RenderGraph& graph, uint64_t frameIndex, double timeSeconds);

		[[nodiscard]] bool IsEmpty() const noexcept { return _instances.empty(); }
		/** 海面高度(ワールド Y。インスタンス無し = 0)。太陽透過率の受光点高度などに使う。 */
		[[nodiscard]] float SeaLevel() const noexcept
		{
			for (const OceanInstance& instance : _instances) { return instance.transform.GetColumn(3).GetY(); }
			return 0.0f;
		}
		[[nodiscard]] const OceanInstance* GetInstance(OceanHandle handle) const { return _instances.get(handle); }
		[[nodiscard]] uint32_t ActiveNodeCount() const noexcept { return _activeNodeCount; }
		[[nodiscard]] OceanSimulation& Simulation() noexcept { return *_simulation; }
		[[nodiscard]] const OceanSimulation& Simulation() const noexcept { return *_simulation; }
		/** r.Ocean.DebugView 相当(0 通常 / 1 変位 / 2 normalFoam)。RenderPipeline が cvar から毎フレーム流す。 */
		void SetDebugView(uint32_t mode) noexcept { _debugView = mode; }
		/** 計測用: 表面評価の要素別無効化(ヘッダ debugView の上位 16bit。OceanShading.slang kOceanSurfaceProfile*)。 */
		void SetSurfaceProfileFlags(uint32_t flags) noexcept { _surfaceProfileFlags = flags; }
		/** r.Ocean.Resolution 相当(0 = コンポーネント値)。値の変化でシミュレーション設定を再適用する。 */
		void SetResolutionOverride(uint32_t resolution);
		/** r.Ocean 相当。false で全 active ノードを即解放する(凍結した海面を残さない)。 */
		void SetEnabled(bool enabled);
		/** r.Ocean.Skirt 相当。false でスカートを解放し再生成しない(計測/被覆外が見えない構図の節約用)。 */
		void SetSkirtEnabled(bool enabled);
		/** r.Ocean.Forward 相当。true = 半透明 forward(屈折/吸収。M2)、false = 不透明 VisBuffer(旧経路)。
		* 変化点で全ノードを解放し、次の UpdateLod がバインディングを差し替えて再取得する。 */
		void SetTranslucentEnabled(bool enabled);
		[[nodiscard]] bool TranslucentEnabled() const noexcept { return _translucent; }
		/** forward の外部入力(シーンコピー/太陽/IBL)。RenderPipeline が AddPasses の前に毎フレーム供給。 */
		void SetForwardInputs(const OceanForwardInputs& inputs) noexcept { _forwardInputs = inputs; }

	private:
		struct VertexSlot final
		{
			rhi::BufferHandle buffer[2]{};       // [0] = 常用 / [1] = velocity 用 ping-pong(遅延確保)
			uint32_t srv[2]{ 0, 0 };
			uint32_t paramOffset{ 0 };
			bool inUse{ false };
			int64_t lastWrittenFrame{ -1 };      // ping-pong の前フレーム有効判定(取得時に -1 リセット)
			uint32_t lastWrittenBuffer{ 0 };     // 最後に書いた側(ping-pong。遠景世代外の凍結頂点の写し元)
		};

		[[nodiscard]] OceanCutParams CutParams(const OceanInstance& instance) const noexcept;
		/** LOD0 ノード辺長(patchLength を全 LOD の量子化ステップの倍数へ揃えた値。EnsureTopology が確定)。 */
		[[nodiscard]] float NodeUnitSize() const noexcept;
		/** LOD のノード量子化ステップ(同 LOD の全ノードで同値。root より粗い段は root 以上の値)。 */
		[[nodiscard]] float LodQuantStep(const uint32_t lod) const noexcept { return _lodQuantStep[lod < kLodCount + 2 ? lod : kLodCount + 1]; }
		void ApplyCut(OceanInstance& instance, const std::vector<OceanNodeKey>& cut);
		void ReleaseAllNodes(OceanInstance& instance);
		void ReleaseNode(OceanActiveNode& node);
		[[nodiscard]] uint32_t AcquireSlot(bool wantVelocity);
		[[nodiscard]] MeshMaterialBinding MakeBinding(const OceanInstance& instance, uint32_t paramOffset) const;
		void UploadSlotHeader(const VertexSlot& slot, const struct MeshVertexQuantization& quant);
		void EnsureTopology();
		void EnsureSkirt(const OceanInstance& instance);
		void ReleaseSkirt();
		[[nodiscard]] Matrix44f NodeTransform(const OceanInstance& instance, const OceanNodeKey& key) const;
		void ApplySimulationSettings(const OceanSettings& settings);
		void UploadParams();

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialShaderCache& _materialShaders;
		MaterialSystem& _materials;
		MeshFeature& _meshFeature;
		std::unique_ptr<OceanSimulation> _simulation;
		rhi::PipelineHandle _vertexGenPipeline{};
		rhi::PipelineHandle _resolvePipeline{};
		rhi::PipelineHandle _forwardPipeline{};   // 半透明 forward(TranslucentForward path + PsOceanForward)
		rhi::PipelineHandle _legacyPipeline{};
		rhi::BufferHandle _paramsBuffer{};
		uint32_t _paramsSrv{ 0 };
		/**
		* スロット別パラメータブロック(不変: slot index + paramsSrv + magic)の MaterialSystem 内オフセット。
		* **生成時に全スロット分を先行登録**する。AcquireSlot(WaterNode::PrepareView = フレーム先頭の
		* MaterialSystem::Flush より後)で登録すると、そのフレームの水面 PS がまだ GPU に無いブロックを読み
		* magic 不一致の診断マゼンタが 1 フレーム出る(Play 開始/レベル読み込み直後の閃光の真因)。
		*/
		std::vector<uint32_t> _slotParamOffsets{};
		std::vector<VertexSlot> _slots{};
		uint32_t _velocitySlotCount{ 0 };                  // ping-pong 2 枚目を確保済みのスロット数(≤ kMaxVelocitySlots)
		std::vector<StaticMeshRenderResource> _topology{}; // LOD 段ごと(bounds 変化で作り直し)
		StaticMeshRenderResource _skirtTopology{};         // 水平線スカート(2097km 平板。mip 最終段のみ)
		bool _skirtTopologyValid{ false };
		MeshHandle _skirtMesh{};                           // スカートの meshlet インスタンス(1 世界 1 枚)
		uint32_t _skirtSlot{ 0xFFFFFFFFu };
		float _skirtOriginX{ 0.0f };
		float _skirtOriginZ{ 0.0f };
		float _skirtQuantBias[3]{};
		float _skirtQuantStep{ 0.0f };
		float _topologyHeightBound{ -1.0f };
		float _topologyHorizontalBound{ -1.0f };
		float _topologyPatchLength{ -1.0f };
		float _nodeUnitSize{ 0.0f };                       // LOD0 ノード辺長(量子化格子へ整合済み。0 = 未確定)
		float _lodQuantStep[kLodCount + 2]{};              // LOD 別の量子化ステップ(+2 = 共有境界が引く lod+1 / lod+2)
		dod::slot_map<OceanInstance> _instances{};
		uint32_t _activeNodeCount{ 0 };
		Vector3f _cameraHint{ 0.0f, 0.0f, 0.0f };
		bool _hasCameraHint{ false };
		float _viewPixelScale{ 0.0f };      // SetScreenDensity(0 = 未受領 = 画面密度で scale しない)
		float _targetPixelsPerQuad{ 0.0f };
		std::vector<Frustum> _frustumsCurrent{};  // 今フレームに登録された view の錐台
		std::vector<Frustum> _frustumsPrevious{}; // 前フレームの全 view(後続ペインの取りこぼし防止)
		FrameGate _frustumGate{}; // 「新フレーム」検出(context ごとに FrameCount が違っても union が崩れない)
		bool _regenerateAllNodes{ false }; // 解像度/スペクトル変更の直後 1 フレームは錐台/遠景間引きを無視して全ノードを再生成
		uint32_t _generatedNodeCount{ 0 };
		uint32_t _quality{ 2 };
		int64_t _skirtWrittenFrame{ -1 };
		int64_t _farEpochFrame{ -1 };              // 遠景の世代(全遠景ノードと遠景接触頂点を最後に揃えて書いたフレーム)
		bool _enabled{ true };
		bool _skirtEnabled{ true };
		bool _translucent{ true };                 // 既定 = 半透明 forward(M2)
		OceanForwardInputs _forwardInputs{};
		uint32_t _debugView{ 0 };
		uint32_t _surfaceProfileFlags{ 0 };
		uint32_t _resolutionOverride{ 0 };
		// フレームに 1 回ゲート(FrameGate.h)。viewport context ごとに異なる FrameCount が混ざっても
		// 先頭のコンテキストだけが cut/パスを駆動し、駆動していたコンテキストが消えても次フレームで復帰する。
		FrameGate _lodGate{};
		FrameGate _passGate{};
	};
}
