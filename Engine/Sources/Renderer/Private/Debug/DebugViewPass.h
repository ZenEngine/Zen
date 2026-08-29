#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** バッファ可視化モード。シェーダ側 DebugView.slang の kDebugView* と値を一致させること。 */
	enum class DebugViewMode : int32_t
	{
		None = 0,
		Albedo,
		Normal,
		Roughness,
		Metallic,
		Depth,
		Ssao,
		SceneColorHdr,
		RtAlbedo,   // 8: カメラレイの RayQuery(TLAS/シェーディングテーブル検証)
		RtNormal,   // 9: レイヒットの幾何法線
		RtInstance, // 10: エントリ index の色分け(インスタンス/ジオメトリ境界)
		AmbientSh,  // 11: 現在の拡散アンビエント SH(gi.bakeprobe 前後の比較)
		Hzb,        // 12: 深度ピラミッド(Hi-Z)。GPU オクルージョンカリングの土台の確認用
		Meshlet,    // 13: VisBuffer のメッシュレット分割(要 r.VisBuffer 1)。ラスタが何を書いたかが直接見える
		PipelineAttribution, // 14: どのジオメトリ経路が各画素を描いたか(緑=VisBuffer/メッシュレット 赤=レガシー)
		// ---- マイクロポリゴン(MPH)デバッグビュー(要 r.VisBuffer 1。VisBuffer payload から復元) ----
		TriangleDensity,     // 15: 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満)
		ClusterLod,          // 16: クラスタ LOD 段(cullInfo.lodError の log2 バンド)
		RasterClass,         // 17: SW/HW ラスタ帰属(hybrid の slotClass)
		Overdraw,            // 18: 画素あたりのラスタ回数(HW 経路の PS カウンタ)
		Unlit,               // 19: ライティング無し(ジオメトリ=アルベド、背景=空の HDR に露出のみ)

		Count
	};

	/** VisBuffer 系のモード(payload の復号が要る)。DebugViewPass が VisBuffer を Read 宣言するモードの集合。 */
	[[nodiscard]] constexpr bool DebugViewModeUsesVisBuffer(const DebugViewMode mode) noexcept
	{
		return mode == DebugViewMode::Meshlet || mode == DebugViewMode::PipelineAttribution
			|| mode == DebugViewMode::TriangleDensity || mode == DebugViewMode::ClusterLod
			|| mode == DebugViewMode::RasterClass;
	}

	/** DebugViewPass::AddPass へ渡す可視化対象のハンドル束(RenderPipeline がその場で詰める)。 */
	struct DebugViewInputs final
	{
		RGTextureHandle albedo{};        // G-Buffer0
		RGTextureHandle normal{};        // G-Buffer1(oct 法線)
		RGTextureHandle rm{};            // G-Buffer2(roughness/metallic)
		RGTextureHandle depth{};         // 深度(reverse-Z)
		RGTextureHandle ssao{};          // SSAO AO term(R8_Uint)
		RGTextureHandle sceneColorHdr{}; // HDR シーンカラー
		RGBufferHandle autoExposureState{}; // 自動露出状態バッファ(SceneColorHdr / AmbientSh の表示露出。無効 = マニュアル露出)
		RGTextureHandle hzb{};           // 深度ピラミッド(Hzb モード。無効 = 未生成)
		uint32_t hzbMip{ 0 };            // Hzb モードで表示する mip レベル
		RGTextureHandle visBuffer{};     // VisBuffer(R32_UINT。Meshlet モード。無効 = r.VisBuffer 0 か VisBuffer 経路に入らなかった)
		// Meshlet モードの GPU 側実値オーバーレイ(S2H 印字)。「args は非ゼロなのに 1 画素も出ない」を
		// CPU 経由の推測ではなく **シェーダが読んだ値そのもの**で切り分けるための入力。
		RGBufferHandle meshletCounters{};    // [0]=可視インスタンス数 [4]=合計スロット数(= DrawIndirect count)
		RGBufferHandle meshletDispatchArgs{}; // uint3 = D3D12_DISPATCH_MESH_ARGUMENTS(グループ数 = 合計スロット数)
		RGBufferHandle meshletVisibleList{}; // uint2 {instanceIndex, meshletIndex}
		RGBufferHandle meshletOccludedFlags{}; // per-slot occluded フラグ(debug 赤塗り。無効 = debug off)
		RGBufferHandle meshletSlotClass{};     // hybrid の密 slotClass(RasterClass モード。無効 = 非 hybrid = 全 HW)
		RGBufferHandle overdraw{};             // 画素毎ラスタ回数(uint × w×h。Overdraw モード。無効 = 未計上)
		uint32_t meshletInstancesSrv{ 0xFFFFFFFFu }; // MeshletInstanceGpu 配列(128B)。グラフ外 = bindless index 直渡し
		// ---- グラフ外リソース(bindless index 直渡し) ----
		uint32_t tlasSrv{ 0xFFFFFFFFu };        // RT モード用(無効 = RT シーン未構築)
		uint32_t shadeTableSrv{ 0xFFFFFFFFu };
		uint32_t shadeTableOffset{ 0 };
		uint32_t ambientShSrv{ 0xFFFFFFFFu };   // AmbientSh モード用(baked or 空)
	};

	/**
	* バッファ可視化(デバッグビュー)のフルスクリーンパス。per-view の表示モード
	* (RenderViewSettings.viewMode。RenderPipeline が毎フレーム DebugViewMode へ写像する)で切り替え、
	* 選択バッファを表示用 LDR へ変換して返す。
	* 可視化中は最終出力へ寄与しないパス(ライティング/スカイ/トーンマップ等)が RenderGraph の
	* 参照カウントカリングで自動的に消えるため、専用の分岐は不要。
	*/
	class ZNRENDERER_API DebugViewPass final
	{
	public:
		DebugViewPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~DebugViewPass();

		DebugViewPass(const DebugViewPass&) = delete;
		DebugViewPass& operator=(const DebugViewPass&) = delete;

		/**
		* 可視化パスを graph へ積み、LDR 出力(B8G8R8A8)のハンドルを返す。mode は None/Count 以外であること。
		* RT モード(RtAlbedo/RtNormal/RtInstance)はカメラレイ復元用に view の invViewProj/cameraPos を使う。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, const DebugViewInputs& inputs,
			uint32_t width, uint32_t height, DebugViewMode mode, float exposure, float nearPlane, RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::PipelineHandle _rtPipeline{}; // RayQuery 入り(DXR 対応デバイスのみ生成。無効なら RT モードは基本 PSO へ)
	};
}
