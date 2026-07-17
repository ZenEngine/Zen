#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <memory>
#include <unordered_map>

namespace zen
{
	class HzbPass;
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;
	struct MeshletShadowContext;

	/** CSM の設定(CVar からは r.Shadow / r.Shadow.Distance / r.Shadow.SDSM。他はコード既定)。 */
	struct ShadowSettings final
	{
		float distance{ 60.0f };        // シャドウが届く最大距離(m)。以遠はライティング側でフェード
		uint32_t resolution{ 2048 };    // カスケード 1 枚の解像度
		float splitLambda{ 0.8f };      // 分割スキームの log/uniform ブレンド(1=log 寄り)
		float slopeScaledDepthBias{ 2.5f };
		int32_t depthBias{ 32 };
		float normalBiasScale{ 1.5f };  // 法線オフセット = カスケードのワールドテクセルサイズ × これ
		float casterMargin{ 30.0f };    // ライト後方へ near を引く距離(視錐台外のキャスターを拾う。パンケーキング併用)
		bool sdsm{ true };              // SDSM: 深度リダクションで分割レンジを可視深度へタイトフィット
	};

	/** 1 カスケードの出力(ライティングパスへ渡す)。 */
	struct ShadowCascade final
	{
		Matrix44f viewProj{ Matrix44f::Identity }; // world→シャドウ clip(標準 Z: 近=0)
		float texelWorldSize{ 0.0f };              // ワールド空間のテクセルサイズ(法線オフセットバイアス用)
	};

	/** AddPasses の結果。count==0 はシャドウ無し(ライト無し/無効)。 */
	struct ShadowOutput final
	{
		static constexpr uint32_t kCascadeCount{ 4 };
		RGTextureHandle maps[kCascadeCount]{};
		ShadowCascade cascades[kCascadeCount]{};
		float splits[kCascadeCount]{};  // 各カスケードの far 分割距離(ビュー深度)。シェーダの選択に使う
		float nearPlane{ 0.0f };        // カメラ near(reverse-Z 深度のビュー深度線形化用)
		uint32_t count{ 0 };
	};

	/**
	* CSM(カスケードシャドウマップ)。太陽(先頭 DirectionalLight)専用。
	*
	* - **安定化フィット**: カスケードはビュー錐台スライスのバウンディングスフィアに合わせ、ライト空間で
	*   テクセルグリッドへスナップする(カメラ回転・移動でシャドウ縁がちらつかない)。
	* - 分割は practical split scheme(log/uniform を splitLambda でブレンド)。
	* - シャドウマップは**標準 Z**(ortho は深度線形で reverse-Z の利得が無く、バイアスを正の慣習に保つ)。
	* - パンケーキング: PSO の depthClipEnable=false で near 手前のキャスターを潰して拾う。
	* - 描画は G-Buffer 用に収集済みの DrawPacket を複製し、PSO(depth-only)と b1(カスケード viewProj)
	*   だけ差し替えて再実行する(ShadowDepth.slang の push 定数レイアウトが MeshGBuffer と一致している前提)。
	*/
	class CascadedShadowRenderer final
	{
	public:
		CascadedShadowRenderer(rhi::Device& device, ShaderLibrary& shaders);
		~CascadedShadowRenderer();

		CascadedShadowRenderer(const CascadedShadowRenderer&) = delete;
		CascadedShadowRenderer& operator=(const CascadedShadowRenderer&) = delete;

		[[nodiscard]] ShadowSettings& Settings() noexcept { return _settings; }

		/**
		* カスケードを計算し、深度パス群(カスケード毎 1 パス)を graph へ積む。
		* lightDirection = 光の進行方向(正規化不要)。packets = メインビューで収集済みの DrawPacket
		* (graph 所有メモリ)。パケットが空でもカスケード行列は返す(全面 lit になるだけ)。
		* meshlet != nullptr でメッシュレット GPU 駆動の追記描画(カスケード毎に ortho LOD カリング →
		* 同一パス内 DispatchMeshIndirect。レガシー提出は MeshletShadowSkip 側が抜いている前提)。
		*/
		[[nodiscard]] ShadowOutput AddPasses(RenderGraph& graph, const RenderView& mainView,
			const Vector3f& lightDirection, Span<const DrawPacket> packets,
			const MeshletShadowContext* meshlet = nullptr);

		/**
		* SDSM の深度リダクション(min/max CS → readback リングへコピー)を積む。G-Buffer の後に呼ぶ。
		* 結果は MaxFramesInFlight 遅延で以後の AddPasses が分割レンジに使う(sdsm=false なら no-op)。
		* リソースは view.ViewId() ごとに分離(複数ビューでスロット衝突・二重 import しない)。
		*/
		void AddDepthReducePasses(RenderGraph& graph, RGTextureHandle sceneDepth, const RenderView& view);

	private:
		/** 1 ビューぶんの SDSM リソース(ViewId キーで遅延生成。ビュー数は少数なので破棄は dtor 一括)。 */
		struct SdsmViewState final
		{
			rhi::BufferHandle minMax{};   // GPU 側の結果(uint×2 = minBits/maxBits)
			rhi::BufferHandle readback{}; // リング(8B × MaxFramesInFlight)。frameIndex % N のスロットへ書く
			// レンジのヒステリシス(拡大=即時、縮小=10%/frame)。カーテン通過等でレンジが急変しても
			// カスケードが 1 フレームで跳ばない(揺り戻しの「崩れ」防止)。
			float smoothedMin{ 0.0f };
			float smoothedMax{ 0.0f };
			bool rangeValid{ false };
		};

		[[nodiscard]] SdsmViewState& GetOrCreateSdsmState(uint64_t viewId);

		/** 指定ビューの readback リングから可視深度レンジ(view 距離)を読む。未確定/無効なら false。 */
		[[nodiscard]] bool TryReadVisibleRange(uint64_t viewId, uint64_t frameIndex, float nearPlane,
			float& outMinDistance, float& outMaxDistance) const;

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};         // depth-only(CSM カスケード)
		ShadowSettings _settings{};

		// ---- SDSM(深度 min/max リダクション + readback リング。per-view)。 ----
		rhi::PipelineHandle _reduceInitPipeline{};
		rhi::PipelineHandle _reducePipeline{};
		std::unordered_map<uint64_t, SdsmViewState> _sdsmStates{}; // ViewId → リソース

		// ---- メッシュレットシャドウの二相オクルージョン(カスケード別の履歴 HZB + 前フレーム viewProj)。
		//      key = ViewId * kCascadeCount + cascade。SDSM/テクセルスナップでカスケード行列は毎フレーム
		//      動くため、前フレームの行列を対で保存してリプロジェクションする。 ----
		struct PrevCascadeState final
		{
			Matrix44f prevViewProj{ Matrix44f::Identity };
			bool valid{ false };
		};
		std::unordered_map<uint64_t, HistoryTexture> _shadowHzbHistories{};
		std::unordered_map<uint64_t, PrevCascadeState> _prevCascadeStates{};
		// カスケード毎の HZB 生成(Max 縮小)。SpdPass が atomic バッファを所有し同一グラフ内で
		// 二重 import できないため、同時使用ぶんの別実体を持つ(RenderPipeline の _phase1HzbPass と同理由)。
		std::unique_ptr<HzbPass> _cascadeHzbPasses[ShadowOutput::kCascadeCount]{};
	};
}
