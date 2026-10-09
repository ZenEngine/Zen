#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnRenderer/RendererApi.h>
#include "../GBuffer/GBufferPass.h" // GBufferOutput / kGBuffer*Format(出力契約を共有)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/MaterialSystem.h> // MaterialBufferRef
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;
	class MeshletScene;
	struct MeshletCullOutputs;
	struct VisBufferOutput;

	/** r.VisBuffer.ResolveAsync: コンピュートリゾルブ(分類 + バケット毎 dispatch)を async compute キューで回すか。 */
	[[nodiscard]] ZNRENDERER_API bool VisBufferResolveAsyncEnabled();

	/**
	* VisBuffer のマテリアルリゾルブ(**コンピュート**): VisBuffer をデコードし、三角形再フェッチ+透視補正
	* バリセントリックでインターポラントを復元、マテリアルを評価して G-Buffer へ UAV で書く。
	*
	* **画素圧縮 + シェーダ毎 DispatchIndirect**: 分類 CS(Passes/VisBufferResolveBin.slang)が 128×128px タイル
	* 単位で同じバケット(= 同じリゾルブシェーダ)の 2×2 quad を詰めたリストと、バケットごとの DispatchIndirect
	* 引数を作る。リゾルブはバケットごとに 1 回の DispatchIndirect(1 グループ = 64 レーン = 16 quad が満杯)。
	* quad 単位なのは暗黙微分(グラフで加工した UV の Sample)を SM 6.6 のコンピュート微分で保つため
	* (VisBufferResolve.slang 冒頭)。旧来の「8x8 タイルクアッド × バケット数の draw + PS の discard」は
	* 混在タイルで他バケットの画素ぶん PS が空回りしていた。
	*
	* 出力は AddGBufferPass と同じ GBufferOutput 契約(深度は VisBuffer ラスタのものを通す)なので、
	* SSAO/ライティング以降は無変更で動く。
	*/
	class ZNRENDERER_API VisBufferResolvePass final
	{
	public:
		VisBufferResolvePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VisBufferResolvePass();

		VisBufferResolvePass(const VisBufferResolvePass&) = delete;
		VisBufferResolvePass& operator=(const VisBufferResolvePass&) = delete;

		/**
		* リゾルブの書き先 G-Buffer(RT | SRV | UAV。深度は VisBuffer ラスタのもの)を作る。clear = RTV で 0 クリアするパスを積む
		* (背景 = リゾルブが書かない画素の値。レガシー描画が先に Clear_Store で描くなら false)。リゾルブは UAV で覆われた画素だけ書く。
		* 初期化を RTV クリアにするのは、RT 兼 UAV の資源を最初に UAV で書くと旧デバッグ層(inbox D3D12)が ERROR 1422 を出すため。
		*/
		[[nodiscard]] GBufferOutput CreateTargets(RenderGraph& graph, uint32_t width, uint32_t height,
			const VisBufferOutput& visBuffer, bool clear = true) const;

		/**
		* レガシー描画(非メッシュレットの G-Buffer ラスタ)の**前**の深度を写す。レガシー描画(と二相の相2)の後に
		* AddLegacyMaskPass がこれと現在の深度を比べ、レガシーが勝った画素のマスクへ書き換える(= レガシー描画を
		* リゾルブより先に置ける = リゾルブの後ろにグラフィックスの G-Buffer 書き込みが残らず、async compute で
		* シャドウと重ねられる)。
		*/
		[[nodiscard]] RGTextureHandle AddCaptureDepthPass(RenderGraph& graph, uint32_t width, uint32_t height,
			RGTextureHandle depth) const;

		/**
		* レガシー描画(と二相の相2)の後: captured(AddCaptureDepthPass の結果)と現在の深度を比べ、レガシーが勝った画素の
		* マスクへ in-place で書き換えて返す。phase2Payload = 二相の相2 専用 payload(相2 がレガシーの手前で勝った画素は
		* 深度が変わってもリゾルブ対象。無効 = 相2 なし)。**async スコープの外で呼ぶ**こと: 深度の読み合併は
		* readOnly DSV を含むと direct キュー専用レイアウトになり、compute キューからは読めない。
		*/
		[[nodiscard]] RGTextureHandle AddLegacyMaskPass(RenderGraph& graph, uint32_t width, uint32_t height,
			RGTextureHandle depth, RGTextureHandle captured, RGTextureHandle phase2Payload = {}) const;

		/**
		* 分類 + バケット毎のリゾルブ dispatch を target へ積む(リゾルブ対象の画素だけ書く = 背景とレガシー画素は触らない)。
		* legacyMask = AddLegacyMaskPass の結果(無効 = レガシー描画なし)。visBuffer は最終状態(相1 + 相2 合流済み)。
		* async compute にするかは呼び出し側の RenderGraph::AsyncComputeScope が決める(このパスのアクセスは全て
		* コンピュートキュー互換 = 深度は読まない)。
		*/
		/**
		* extraReads = マテリアル評価が bindless で直読みする、**このグラフ内で書かれた**永続テクスチャ(地形の合成地表など)。
		* 宣言しないと依存辺が出ず、async compute のリゾルブが書き手(グラフィックスキュー)と並走する。
		*/
		void AddResolvePasses(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
			const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
			float timeSeconds, const GBufferOutput& target, RGTextureHandle legacyMask,
			Span<const RGTextureHandle> extraReads = {});

		/** CreateTargets(クリア)+ AddResolvePasses(レガシー無し)。 */
		[[nodiscard]] GBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
			const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
			float timeSeconds = 0.0f);

		/**
		* マテリアルの Exposure ノードが読む露出(MaterialObjectContext.md O4)。状態バッファの SRV + 1(0 = 無し)と Manual の値。
		* 描画時点では前フレームの確定値(今のフレームの自動露出はこの結果から求める)。AddResolvePasses の前に設定する。
		*/
		void SetViewExposure(const uint32_t exposureStateSrvPlusOne, const float manualExposure) noexcept
		{
			_exposureStateSrvPlusOne = exposureStateSrvPlusOne;
			_manualExposure = manualExposure;
		}

	private:
		rhi::Device& _device;
		uint32_t _exposureStateSrvPlusOne{ 0 };
		float _manualExposure{ 1.0f };
		rhi::PipelineHandle _clearPipeline{};        // CsResolveBinClear
		rhi::PipelineHandle _captureDepthPipeline{}; // CsResolveBinCaptureDepth
		rhi::PipelineHandle _markLegacyPipeline{};   // CsResolveBinMarkLegacy
		rhi::PipelineHandle _countPipeline{};        // CsResolveBinCount
		rhi::PipelineHandle _scanTilesPipeline{};    // CsResolveBinScanTiles
		rhi::PipelineHandle _scanBucketsPipeline{};  // CsResolveBinScanBuckets
		rhi::PipelineHandle _scatterPipeline{};      // CsResolveBinScatter
	};
}
