#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderBlackboard.h>
#include <ZnRenderer/Pipeline/SceneTextures.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class DirectionalLightFeature;
	class MeshletScene;
	class PointLightFeature;
	class RenderGraph;
	class RenderScene;
	class RenderView;
	class SkyLightFeature;
	class SpotLightFeature;
	class ViewState;
	struct RenderPipelineDesc;

	/** 実行分岐(view の表示モードから RenderPipeline::SelectBranch が 1 つ選ぶ)。 */
	enum class RenderBranch : uint8_t
	{
		Main = 0,      // 通常描画
		Wireframe = 1, // 全パイプライン置換(線描画)
		DebugView = 2, // バッファ可視化(ポスト後に置き換え)
	};

	[[nodiscard]] constexpr const char8_t* RenderBranchName(const RenderBranch branch) noexcept
	{
		switch (branch)
		{
		case RenderBranch::Main: return u8"Main";
		case RenderBranch::Wireframe: return u8"Wireframe";
		case RenderBranch::DebugView: return u8"DebugView";
		}
		return u8"?";
	}

	// ============================================================================================
	// 描画の段の間で受け渡す値の型。RenderGraph ハンドル / SRV / feature ポインタの束。
	// 既定値 = 「まだ作られていない / その機能は Off」。
	// 多くの段が読むものは RenderFrame::blackboard に置く(ZEN_RENDER_BLACKBOARD_TYPE を付けた型。パス私有型を持つものは
	// Renderer 内部の Pipeline/FrameBlackboardTypes.h)。作ってすぐ隣が使うものは RenderPipeline::Render 内の引数と戻り値で渡す。
	// ============================================================================================

	/** 収集の結果: view の draw list(graph 寿命へコピー済み)と VisBuffer 経路の有効判定。 */
	struct FrameDrawLists final
	{
		bool visBufferEnabled{ false };
		Span<const DrawPacket> gbuffer{};
		Span<const DrawPacket> shadow{};
		Span<const DrawPacket> shadowDistance{}; // Masked のみ(ポイントライト距離マップ用)
		Span<const DrawPacket> velocity{};
		Span<const DrawPacket> picking{};
		Span<const DrawPacket> selection{};
		Span<const DrawPacket> wireframe{};      // ViewMode::Wireframe のみ(他モードは空)
		Span<const DrawPacket> editorIcon{};     // エディタ開発アイコン(奥→手前ソート済み)
		Span<const DrawPacket> translucent{};    // 半透明 forward(遠→手前ソート済み)
		// DOF / モーションブラーの後に合成する半透明(TranslucentAfterDof リスト。遠→手前ソート済み。TranslucencyPass.md §10)
		Span<const DrawPacket> translucentAfterDof{};
		Span<const DrawPacket> water{};          // 水面 forward(Water リスト)
		// 影の受光面の印(r.Shadow.Meshlet.Occlusion 2 のときだけ。半透明・水面の洗い済み packet。ShadowReceiver リスト)
		Span<const DrawPacket> shadowReceiver{};
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameDrawLists);

	/** 太陽方向の大気透過率(view の準備で CPU 積分。ライティング/フォグ/水の太陽項に掛ける)。 */
	struct FrameSunTransmittance final
	{
		Vector3f camera{ 1.0f, 1.0f, 1.0f }; // カメラ高度
		Vector3f sea{ 1.0f, 1.0f, 1.0f };    // 海面高度(海洋 forward 用)
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameSunTransmittance);

	/** G-Buffer(3 枚 + 深度)と VisBuffer 経路の可視化用ハンドル。 */
	struct FrameGBuffer final
	{
		GBufferOutput textures{};
		bool fromVisBuffer{ false };
		RGTextureHandle visBufferTexture{}; // Meshlet 可視化(ViewMode::Meshlet)用。VisBuffer 経路でだけ有効
		RGBufferHandle overdrawBuffer{};    // Overdraw 可視化用。そのモードのときだけ計上
		RGTextureHandle phase1HzbTexture{}; // 二相化の相1 Hi-Z(hzb1)。Hi-Z 可視化の検証用
		uint32_t phase1HzbMips{ 0 };
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameGBuffer);

	/** Velocity(AddVelocity が作る。RG16F・UV 差 cur−prev。0 = 静止)。texture が無効 = 消費者なし。水 / 髪 / TAA / ポストが書き足す。 */
	struct FrameVelocity final
	{
		RGTextureHandle texture{};
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameVelocity);

	/** ライト/IBL 入力(scene の feature から解決した SRV/件数/ready)。 */
	struct FrameLightInputs final
	{
		const PointLightFeature* pointLights{ nullptr };
		const SpotLightFeature* spotLights{ nullptr };
		const DirectionalLightFeature* directionalLights{ nullptr };
		const SkyLightFeature* skyLight{ nullptr };
		bool skyLightReady{ false };
		bool probeReady{ false };                                // ready なローカルプローブが 1 個以上ある
		uint32_t skyOnlyShSrv{ rhi::InvalidBindlessIndex };      // プローブ非依存の純スカイ SH
		uint32_t skyIrradianceShSrv{ rhi::InvalidBindlessIndex };
		uint32_t prefilteredEnvSrv{ rhi::InvalidBindlessIndex };
		uint32_t envBrdfLutSrv{ rhi::InvalidBindlessIndex };
		uint32_t reflectionProbeBufferSrv{ rhi::InvalidBindlessIndex }; // GpuReflectionProbe 配列(ready のみ)
		uint32_t reflectionProbeCount{ 0 };
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameLightInputs);

	/**
	* HDR シーンカラーと深度(内部解像度)。ライティングが作り、以降の各段が color を順に差し替える。
	* depth は D32・reverse-Z(G-Buffer の深度と同じ実体)。
	*/
	struct FrameSceneColor final
	{
		RGTextureHandle color{};
		RGTextureHandle depth{};
		bool pathTraced{ false }; // AddPathTracer がこのフレームの color を置き換えた
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameSceneColor);

	/**
	* 最終出力(AddTonemap、または置き換え表示の AddWireframe / AddDebugView が確定し、AddFxaa とオーバーレイが差し替える)。
	* color の契約 = **LDR・sRGB 符号化**・B8G8R8A8(SDR の 10 bit の窓のシーンは R10G10B10A2 = LdrOutputFormat。HdrOutput.md §11)・
	* 出力解像度(Main)。α の意味は表示先で変わる(Docs/Design/HdrOutput.md §3): SDR = 不透明の完成画像(α 未使用)。HDR = hdrColor の上に
	* 重ねる SDR の層(premultiplied α)。hdrColor が無い(置き換え表示)ときは不透明の SDR 画像として紙白の明るさで表示される。
	* hdrColor = HDR 表示のときのシーン(AddTonemap が HDR 出力時だけ書く)。契約 = **表示リニア・1.0 = 100 nits・Rec.709 原色**・
	* R16G16B16A16_Float・α 未使用・出力解像度。SDR 表示では無効。符号化(scRGB / PQ)と SDR の層(color)・UI との合成は
	* 表示側(DisplayCompositor)が行う。HdrOutput.md §3。
	*/
	struct FrameFinalOutput final
	{
		RGTextureHandle color{};
		RGTextureHandle hdrColor{};
	};
	ZEN_RENDER_BLACKBOARD_TYPE(FrameFinalOutput);

	/** 大気散乱 LUT(スカイの後から有効。雲が太陽色の減衰/大気減光に使う)。 */
	struct FrameSkyLuts final
	{
		RGTextureHandle transmittance{};
		RGTextureHandle aerialPerspective{};
	};

	/** Volumetric Fog の積分済みボリューム(永続)。既定 = フォグなし。 */
	struct FrameFogVolume final
	{
		uint32_t integratedSrv{ 0xFFFFFFFFu };
		float maxDistance{ 0.0f };
	};

	/**
	* **出力解像度**の HDR 色と深度(AddUpscale が作る。内部 == 出力ならハンドルは sceneColor / sceneDepth と同一 = コピー無し)。
	* sceneColor / sceneDepth は内部解像度のまま残る。出力解像度で動く段(Tonemap / SceneOverlay)はこれを受け取る。
	* 色空間は線形 HDR(トーンマップ前)、深度は D32 reverse-Z。
	*/
	struct FrameOutputColor final
	{
		RGTextureHandle color{};
		RGTextureHandle depth{};
	};

	/**
	* 露出の解決結果(AddExposure が view の ExposureParams から解く。Main と DebugView の両分岐で走る)。
	* Manual = 固定露出(EV100 → 線形)、Auto = 自動露出パスを積んだ上で状態バッファ(GPU 常駐値が manualExposure より優先)。
	* トーンマップとバッファ可視化が同じ値を読む = 露出の適応は 1 フレーム 1 回だけ進む。
	*/
	struct FrameExposure final
	{
		float manualExposure{ 1.0f };   // 自動露出が無効/Manual のときにトーンマップ前へ掛ける線形露出
		RGBufferHandle autoState{};     // 自動露出の状態バッファ(有効なら GPU 常駐値が manualExposure より優先)
	};

	/**
	* ローカル露出(AddLocalExposure。Main 分岐)。Tonemap が画素ごとの EV 補正を全体露出へ掛ける。
	* 無効なフレーム(強度 0・中立・ポストプロセス非表示 等)は既定値のまま(IsValid() == false)= Tonemap は従来どおり。
	* グリッドは内部解像度の測光色から作る。適用は出力解像度の画素の log 輝度をガイドに読む
	* (設計: Docs/Design/LocalExposureImplementationPlan.md D3 / D4)。値は解決済み(範囲と有限値を保証済み)。
	*/
	struct FrameLocalExposure final
	{
		RGBufferHandle grid{};          // 平滑化後のグリッド(raw・float。形式 = LocalExposureMath.h)。無効 = ローカル露出なし
		uint32_t gridWidth{ 0 };        // タイル数
		uint32_t gridHeight{ 0 };
		uint32_t sourceWidth{ 0 };      // グリッドを作った画像の寸法(内部解像度)
		uint32_t sourceHeight{ 0 };
		float middleGray{ 0.18f };      // ピボット用(ExposureParams)
		float compensationEV{ 0.0f };
		float strength{ 0.0f };         // LocalExposureParams(Sanitized 済み)
		float shadowContrast{ 1.0f };
		float highlightContrast{ 1.0f };
		float maxBrightenEV{ 0.0f };
		float maxDarkenEV{ 0.0f };
		float softMix{ 0.0f };
		uint32_t debugMode{ 0 };        // r.LocalExposure.DebugView

		[[nodiscard]] bool IsValid() const noexcept { return grid.IsValid(); }
	};

	/**
	* Bloom の合成の入力(PostProcessRenderer が作り、AddTonemap が読む)。合成はトーンマップのパスがシーンを読むときに行う
	* = FrameSceneColor::color は Bloom を含まない(露出の測光・アップスケーラ・バッファ可視化は Bloom 無しの HDR を読む)。
	* texture = ピラミッドの最上段(内部解像度の半分)を mip 0 に持つチェーン。無効 = Bloom なし(追加の読みもしない)。
	*/
	struct FrameBloom final
	{
		RGTextureHandle texture{};
		float strength{ 0.0f }; // lerp(scene, bloom, strength)

		[[nodiscard]] bool IsValid() const noexcept { return texture.IsValid(); }
	};

	/**
	* scene 単位の準備(PrepareScene)の**文脈**。view を持たない = view 依存の処理をここに書けない(型で防ぐ)。
	* frameIndex は device のフレーム番号(エンジン全体で 1 つ)。feature の「同一 frameIndex の再呼び出しは no-op」契約に渡す。
	*/
	struct RenderScenePrepareContext final
	{
		RenderGraph& graph;
		const RenderScene& scene;
		const uint64_t frameIndex;
		/**
		* この scene を描く view のどれかがパストレーサを使う(RenderViewSettings::pathTracing)。scene の準備は scene につき
		* フレーム 1 回で、最初に描いた view から呼ばれるので、他の view のぶんは結線層が RenderView::ScenePathTracerDemand へ載せて渡す。
		*/
		const bool pathTracerDemand{ false };
	};

	/**
	* 1 view の描画 1 回ぶんの**文脈**(寿命 = RenderPipeline::Render 1 回)。
	* 固定情報(graph / scene / view / state / 分岐 / フレーム番号)と、**多くの段が読む共通の値の置き場**(blackboard)から成る。
	* 共通の値は型で引く(`frame.blackboard.Get<FrameGBuffer>()`)。誰が作り、誰が読むかは RenderPipeline::Render の呼び出し順が
	* そのまま表す(RenderPipeline.cpp)。作ってすぐ隣が使う値(SSAO・SSR・露出・出力解像度の色 等)は blackboard へ置かず、
	* Render 内の引数と戻り値で渡す。
	*/
	struct ZNRENDERER_API RenderFrame final
	{
		RenderFrame(const RenderPipelineDesc& settings, RenderGraph& graph,
			const RenderScene* scene, RenderView& view, ViewState& state, RenderBranch branch, uint64_t frameIndex);

		RenderFrame(const RenderFrame&) = delete;
		RenderFrame& operator=(const RenderFrame&) = delete;

		const RenderPipelineDesc& settings;  // パイプライン生成時の設定(view 種別)
		RenderGraph& graph;
		const RenderScene* const scene;   // null = 空シーン(クリアのみ)
		RenderView& view;
		ViewState& state;           // view(ViewportId)対応のテンポラル状態(RenderSystem 所有)
		MeshletScene* const meshletScene; // シーン寿命(RenderScene 所有)。null = scene 無し
		const uint32_t width;             // 内部(レンダー)解像度 = view.GetWidth()。シーンを描く全パスはこれで確保する
		const uint32_t height;
		const uint32_t outputWidth;       // 出力解像度 = view.GetOutputWidth()。出力段(LDR/オーバーレイ)はこれで確保する
		const uint32_t outputHeight;
		const RenderBranch branch;        // view の表示モードから選んだ実行分岐
		const uint64_t frameIndex;        // device のフレーム番号(scene 共有 feature の「1 フレーム 1 回」契約に渡す。view.GetFrameIndex() は viewport ローカル)
		RGTextureHandle viewportColor{};  // HDR シーンカラーの出力先(ライティングが書く。Render が生成)

		/** 多くの段が読む共通の値(型で引く。作る段は RenderPipeline::Render の並びを参照)。 */
		RenderBlackboard blackboard;
	};
}
