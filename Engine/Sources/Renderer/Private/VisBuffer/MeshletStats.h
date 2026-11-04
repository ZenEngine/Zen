#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <array>
#include <cstdint>
#include <string>

namespace zen
{
	class MeshletScene;
	class PsoCache;
	class RenderGraph;
	class ShaderLibrary;
	struct MeshletCullOutputs;

	/**
	* メッシュレットの描画量の計数(デバッグ。`stats.Meshlet N` で N フレームごとの平均をログへ出す。0 = 何も積まない)。
	* 主ビューの相 1 / 相 2 と CSM のカスケードごとに、可視クラスタ数・三角形数(内訳: SW 担当・Masked)を GPU で数え、
	* MaxFramesInFlight フレーム遅れで読み戻す(UE との描画量の比較用。Docs/Design/MeshletShadowMasked.md)。
	* 1 つの描画パイプラインの主ビューを想定する(複数の主ビューがあると同じフレームの値が混ざる)。
	*/
	class ZNRENDERER_API MeshletStats final
	{
	public:
		enum class Slot : uint32_t
		{
			MainPhase1 = 0,
			MainPhase2,
			Cascade0,
			Cascade1,
			Cascade2,
			Cascade3,
			Count,
		};
		// [0..7] = MeshletStats.slang の計数、[8] 葉の数 / [9] 判定した仕事の数(階層カリングのカウンタの写し。木の経路だけ)、
		// [10] 根のクラスタ / [11] 根の三角形、[12..22] SW 担当のレーンの埋まり方、[23..26] 多材質クラスタ、[27] 全クラスタの頂点(MeshletStats.slang)、
		// [28] 判定したノード(落ちた子を含む)/ [29] 相 1 で根が残ったインスタンス / [30] 相 2 で見えた根 / [31] 訪ねたノード(残って処理された)
		// (木のカウンタ byte 160..175 の写し。木の経路だけ。相 2 の後は相 1 + 相 2 の累計 = MeshletCull.slang の kHierCounterNodeTests /
		// InstancesVisible / RootsRevived / NodeVisits)。
		// [32..36] ノードが落ちた理由 {細かすぎ, 粗すぎ, 視錐台, 寄与, 遮蔽} / [37..41] クラスタ(Candidates)が落ちた理由 {視錐台, LOD, 寄与, 遮蔽, 裏向き}
		// (木のカウンタ byte 176..215 の写し。相 2 の後は累計 = MeshletCull.slang の kHierCounterNodeReasonBase / kHierCounterClusterReasonBase)。
		// [42] 頂点の矩形で隠れた(判定は通ったが VertexRefine で退避 / 落とした)/ [43] 判定しなかった(予約の外 = 保険の早期 return)
		// (byte 216..223 の写し。同じく累計)/ [44] 相 1 の生存の一覧の件数(byte 8。描いたクラスタ [0] との差 = 同じスロットの重複)。
		// 相 1 の恒等式: Candidates [9] = Σ[37..43] + [44](MeshletCookQuality.md §86)。
		static constexpr uint32_t kValuesPerSlot{ 45 };
		static constexpr uint32_t kSlotCount{ static_cast<uint32_t>(Slot::Count) };

		/**
		* `stats.MicroPoly` の画面の表で選んだビュー(コンソールのコマンド。ゲームスレッドが書き、描画が読む)。Off 以外では計数のパスを積む
		* (stats.Meshlet が 0 でも)。表は MicroPolyStatsPass(SceneOverlay ノード)。
		*/
		enum class OverlayView : uint32_t
		{
			Off = 0,
			Main,     // 主ビュー(Main = 相 1 / Post = 相 2 / Total)
			Shadow,   // 影の全カスケード(0〜3 / Total)
			Cascade0, // 影の 1 カスケード
			Cascade1,
			Cascade2,
			Cascade3,
		};
		[[nodiscard]] static OverlayView CurrentOverlayView() noexcept;

		/** 直近に読み戻した各スロットの値(平均しない = MaxFramesInFlight フレーム前の 1 フレーム)。validMask = 読めたスロット(Slot の bit)。 */
		struct LatestValues final
		{
			std::array<std::array<uint32_t, kValuesPerSlot>, kSlotCount> values{};
			uint32_t validMask{ 0 };
		};
		[[nodiscard]] const LatestValues& Latest() const noexcept { return _latest; }

		MeshletStats(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~MeshletStats();

		MeshletStats(const MeshletStats&) = delete;
		MeshletStats& operator=(const MeshletStats&) = delete;

		/** stats.Meshlet か stats.MicroPoly が有効か(無効なら呼び出し側は AddCount を積まない)。 */
		[[nodiscard]] static bool Enabled();

		/** 今フレームが可視リストの書き出し(stats.Meshlet.DumpVisible)を写すフレームか(BeginFrame の後)。主ビューの監査の旗に使う。 */
		[[nodiscard]] bool DumpRequested() const noexcept { return _dumpRequested; }

		/** フレームの頭で呼ぶ: MaxFramesInFlight 前の結果を読んで集計し、N フレームごとにログへ出す。 */
		void BeginFrame(uint64_t frameIndex);

		/**
		* 可視リストの範囲を数えるパスを積む。rangeArgs = 範囲の DispatchMesh 引数(グループ数 = 要素数)、appendRange = 先頭を
		* counters[byte8] にする(相 2)、swSplit = 可視リストが [HW][SW] の 2 区画(先頭からの index >= counters[byte16] が SW)。
		*/
		void AddCount(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
			RGBufferHandle rangeArgs, bool appendRange, bool swSplit, Slot slot);

	private:
		LatestValues _latest{};

		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _countPipeline{};
		rhi::BufferHandle _readback{}; // MaxFramesInFlight × kSlotCount × 8 uint
		uint64_t _frameIndex{ 0 };
		std::array<uint32_t, rhi::MaxFramesInFlight> _writtenMask{};   // フレームのリングの位置ごとに書いたスロット
		std::array<uint64_t, rhi::MaxFramesInFlight> _writtenFrame{};  // そのリングの位置を書いたフレーム + 1
		std::array<std::array<uint64_t, kValuesPerSlot>, kSlotCount> _sums{};
		std::array<uint32_t, kSlotCount> _samples{};
		uint32_t _framesAccumulated{ 0 };
		// MeshletScene のバケット構成(AddCount が最後に見た値。ログは BeginFrame で出すので持ち越す)。
		// masked = VisBufferRaster が opaque に加えて起動するバケット毎の DispatchMeshIndirect の本数、twoSided = cull None の別起動の有無。
		uint32_t _liveBucketCount{ 0 };
		uint32_t _maskedBucketCount{ 0 };
		bool _hasTwoSidedBuckets{ false };

		// 可視リストの書き出し(stats.Meshlet.DumpVisible = 書き出し先のパス。空 = しない。MeshletCookQuality.md §17)。
		// ログを出したフレームの次のフレームで主ビューの相 1 / 相 2 と CSM カスケード 0〜3 の可視クラスタ {インスタンス, クラスタ} を専用の readback へ写し、
		// MaxFramesInFlight フレーム後に、写したときのインスタンスとメッシュレコードの控えと一緒にテキストへ書く(上書き)。
		void WriteVisibleDump();
		bool _dumpRequested{ false };
		uint64_t _dumpFrame{ 0 };      // 写したフレーム + 1(0 = 書き出し待ちなし)
		uint32_t _dumpSlotMask{ 0 };   // 写したスロット(Slot の bit)
		std::array<rhi::BufferHandle, kSlotCount> _dumpReadback{};
		std::array<uint64_t, kSlotCount> _dumpReadbackBytes{};
		std::array<uint32_t, kSlotCount> _dumpCapacity{};
		std::string _dumpSnapshot{};   // 写したときのインスタンス / メッシュレコードの控え(テキスト)
		// 監査(MeshletHierarchyCull.md §13): 主ビュー相 1 の木の歩き方(段・インスタンス)とメッシュの木の形。書き出しのファイルへ L / A / T の行で足す。
		rhi::BufferHandle _auditInstancesReadback{};
		rhi::BufferHandle _auditMeshesReadback{};
		uint64_t _auditInstancesBytes{ 0 };
		uint64_t _auditMeshesBytes{ 0 };
		uint32_t _auditInstanceCount{ 0 };
		uint32_t _auditMeshCount{ 0 };
		bool _auditCopied{ false };
	};
}
