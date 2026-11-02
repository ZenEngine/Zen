#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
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

	/**
	* 主ビューの SW ラスタの wave 詰め版(CsVisBufferSwRasterPacked)の 1 グループが受け持つクラスタ数。VisBufferSwRaster.slang の
	* kSwPackClustersPerGroup と同じ値。wave 詰めのときは主ビューのカリングのビュー(MeshletCullViewParams::swClustersPerGroup)へ入れ、
	* SW 担当の起動引数を ceil(SW 担当の数 / これ) にする(Docs/Design/RenderPipeline.md §2-1-l)。
	*/
	inline constexpr uint32_t kVisBufferSwPackClustersPerGroup{ 4 };
	inline constexpr uint32_t kVisBufferSwTileSize{ 32 };

	/**
	* VisBuffer ソフトウェアラスタ(Nanite 型・要 64bit アトミック)。小メッシュレットをコンピュートで
	* ラスタし、スクリーンサイズの 64bit バッファ(`depth<<32 | payload`)へ `InterlockedMax64` で書く。
	* materialize パスが payload を R32_UINT VisBuffer へ、depth を D32(reverse-Z)へ展開する
	* (= 既存リゾルブ・下流は無改修。HW と同一の VisBuffer/深度契約)。
	*
	* Stage 1(全 SW モード): カリングの可視リスト + dispatch args(HW と共有)をそのまま消費して全
	* メッシュレットを SW ラスタし、HW をバイパスした最終 VisBuffer/深度を返す。
	*/
	class ZNRENDERER_API VisBufferSwRasterPass final
	{
	public:
		VisBufferSwRasterPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~VisBufferSwRasterPass();

		VisBufferSwRasterPass(const VisBufferSwRasterPass&) = delete;
		VisBufferSwRasterPass& operator=(const VisBufferSwRasterPass&) = delete;

		/**
		* SW ラスタ + materialize を積み、R32_UINT VisBuffer + D32 深度(= VisBufferOutput)を返す。
		* `cull.visibleList`(SW 対象メッシュレット)と `cull.meshDispatchArgs`(グループ数 = スロット数)を消費。
		*/
		[[nodiscard]] VisBufferOutput AddPass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj);

		/**
		* Stage 2 ハイブリッド: カリングが分類した SW スロット(cull.slotClass=1)だけを SW ラスタし、
		* HW ラスタ済みターゲット(hwTarget)へ **深度テスト(Greater)でマージ追記**する(近い方が勝つ)。
		* HW 側は同じ slotClass で SW スロットをスキップ済み = 判定1箇所なので二重描画も穴もない。
		* SW 未書き画素は discard で HW を保持。
		* clearTarget = true はターゲットを先に 0 クリアする(SW を先に描く比較用。後続 HW は追記すること)。
		* precomputedTileMarks が有効なら、同じ描画行列・寸法でカリングが書いたタイル bitset を使い、頂点の再処理を省く。
		*/
		void AddMergePass(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			const VisBufferOutput& hwTarget, bool clearTarget = false, RGBufferHandle precomputedTileMarks = {});

		/**
		* ハイブリッドのクリアと合成を、SW クラスタが触れる 32x32 画素のタイルに限定する(比較用・既定 false)。
		* SW 専用の起動引数がある区画経路では SW 数 0 のクリア/合成も間接引数で省く。旧リスト経路は非対象タイルを処理しない。
		*/
		void SetPartialTiles(const bool partialTiles) noexcept { _partialTiles = partialTiles; }
		/** カリングで初期化・印付けする 32x32 画素の bitset を確保する。作成直後の内容は未定義。 */
		[[nodiscard]] static RGBufferHandle CreateTileMarks(RenderGraph& graph, uint32_t width, uint32_t height);
		/** 検証用: 直近の AddMergePass が作った bitset / 間接引数。同じグラフ内でのみ有効。通常は読み戻さない。 */
		[[nodiscard]] RGBufferHandle LastTileMarksForTests() const noexcept { return _lastTileMarks; }
		[[nodiscard]] RGBufferHandle LastTileArgsForTests() const noexcept { return _lastTileArgs; }

		/**
		* 検証用: true = 全三角形を near クリップの経路で処理する(投影済みの頂点を使う早道を通さない)。
		* 早道と結果がビット一致することをテストで比べるためのスイッチ。本番は既定(false)のまま。
		*/
		void SetForceClipPathForTests(const bool force) noexcept { _forceClipPath = force; }

		/**
		* wave 詰め(r.VisBuffer.SwRaster.WavePack): true = ハイブリッドの SW 区画を 1 グループ kVisBufferSwPackClustersPerGroup
		* クラスタの wave 詰め版でラスタする(結果は旧版とバイト一致)。カリングの前に設定し、同じフレームのカリングのビューへ
		* SwClustersPerGroup() を入れること(起動の引数の割り算と対)。全 SW(AddPass)は常に旧版。
		*/
		void SetWavePack(const bool wavePack) noexcept { _wavePack = wavePack; }
		/** ハイブリッドのカリングのビューへ入れる MeshletCullViewParams::swClustersPerGroup(wave 詰めなら 4、旧版は 1)。 */
		[[nodiscard]] uint32_t SwClustersPerGroup() const noexcept { return _wavePack ? kVisBufferSwPackClustersPerGroup : 1u; }

		/**
		* スキャンライン版(r.VisBuffer.SwRaster.Scanline): true = CsVisBufferSwRasterScanline(wave の中に x 幅のある三角形があれば
		* 行ごとの x の区間だけを書く。結果は矩形版とバイト一致。Docs/Design/RenderPipeline.md §2-1-l)。全 SW・ハイブリッドの両方で効く。
		* ハイブリッドで wave 詰め(SetWavePack)が立っていればそちらが優先(wave 詰め版は矩形版のまま)。
		*/
		void SetScanline(const bool scanline) noexcept { _scanline = scanline; }

		/**
		* 検証用: 有効なら、SW ラスタが三角形を描いたループを数える(uint 2 個: [0] = スキャンライン版、[1] = 矩形版。同じグラフの
		* バッファ・8 B 以上・0 クリア済み)。次の AddPass / AddMergePass から効く。本番は使わない(無効 = 数えない)。
		*/
		void SetTestCountersForTests(const RGBufferHandle counters) noexcept { _testCounters = counters; }

	private:
		struct RasterOutput
		{
			RGBufferHandle pixels{};
			RGBufferHandle tileMarks{};
			RGBufferHandle tileArgs{}; // byte 0 = clear DispatchIndirect、byte 16 = merge DrawIndirect
		};
		/**
		* 共通部: 64bit SW バッファ確保 → 0 クリア → SW ラスタ(DispatchIndirect)。AddPass(全 SW)と
		* AddMergePass(ハイブリッド = useSlotClass で SW 担当スロットのみ)が共有する。
		*/
		[[nodiscard]] RasterOutput AddClearAndRasterPasses(
			RenderGraph& graph, uint32_t width, uint32_t height,
			const MeshletScene& scene, const MeshletCullOutputs& cull, const Matrix44f& viewProj,
			bool useSlotClass, const char8_t* bufferName, RGBufferHandle precomputedTileMarks = {});

		rhi::Device& _device;
		bool _forceClipPath{ false };
		bool _wavePack{ false };
		bool _scanline{ false };
		bool _partialTiles{ false };
		RGBufferHandle _testCounters{};
		RGBufferHandle _lastTileMarks{};
		RGBufferHandle _lastTileArgs{};
		rhi::PipelineHandle _clearPipeline{};      // 64bit バッファ 0 クリア(compute)
		rhi::PipelineHandle _tileInitPipeline{};   // タイルの印と間接引数を初期化
		rhi::PipelineHandle _tileMarkPipeline{};   // SW クラスタを包む矩形のタイルに印
		rhi::PipelineHandle _tileClearPipeline{};  // 印のあるタイルだけ 64bit バッファをクリア
		rhi::PipelineHandle _rasterPipeline{};     // SW ラスタ(compute・InterlockedMax64)
		rhi::PipelineHandle _rasterPackedPipeline{}; // 同上の wave 詰め版(ハイブリッドの SW 区画だけ)
		rhi::PipelineHandle _rasterScanlinePipeline{}; // 同上のスキャンライン版
		rhi::PipelineHandle _materializePipeline{}; // 64bit → R32_UINT + SV_Depth(graphics fullscreen・Always/Clear)
		rhi::PipelineHandle _mergePipeline{};       // 同上だが深度テスト Greater(HW ターゲットへマージ追記)
		rhi::PipelineHandle _tileMergePipeline{};   // 印のないタイルを VS で退化させる合成
	};
}
