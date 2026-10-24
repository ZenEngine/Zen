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

	/**
	* 画面へ投影した髪の線分(32B。シェーダ側 HairScreenSegment と同じ並び。Docs/Design/StrandHair.md §4.3)。
	* 位置は画素座標(画素中心 = 整数 + 0.5)、奥行きは視点距離(正。奥ほど大きい)。
	*/
	struct HairScreenSegment final
	{
		float p0[2]{ 0.0f, 0.0f };
		float p1[2]{ 0.0f, 0.0f };
		float z0{ 1.0f };
		float z1{ 1.0f };
		float width{ 1.0f };   // 幅(画素)
		// bit0..21 = 根側の点の番号(色バッファの添字。先側 = +1)/ bit22 = ストランドの根の線分 / bit23 = 先の線分 /
		// bit24..31 = ストランド乱数(8bit。件数超過時の本数の間引き)。同じストランドの線分は番号が連続していること
		// (折れ曲がりの継ぎ目で次の線分を読む)。
		uint32_t packed{ 0 };

		static constexpr uint32_t kPointMask{ 0x3FFFFFu };
		static constexpr uint32_t kRoot{ 1u << 22 };
		static constexpr uint32_t kTip{ 1u << 23 };
		[[nodiscard]] static constexpr uint32_t Pack(const uint32_t pointIndex, const bool root, const bool tip, const uint32_t random8) noexcept
		{
			return (pointIndex & kPointMask) | (root ? kRoot : 0u) | (tip ? kTip : 0u) | ((random8 & 0xFFu) << 24);
		}
	};
	static_assert(sizeof(HairScreenSegment) == 32);

	/** ラスタの設定(§4.3 の上限)。 */
	struct HairRasterSettings final
	{
		uint32_t maxEntries{ 8'000'000 };   // 線分番号バッファの件数の上限(× 4B)
		uint32_t maxTileEntries{ 4096 };    // 1 タイル(16×16 画素)の件数の上限
		float keyNear{ 0.05f };             // 深度の鍵(16bit・対数)の範囲。範囲外は端へ寄せる
		float keyFar{ 500.0f };
		float depthCoverage{ 0.5f };        // 手前からの累積被覆がこれを超えた層の深度を HairDepth へ書く
		float lodKeep{ 1.0f };              // 本数 LOD で残したストランドの割合(投影と同じ値)。被覆を 1/lodKeep 倍する
		// 手前からの打ち切り: タイルの線分を視点距離で 8 枚の升に分けて手前から書き、全画素の透過率がこれを下回ったら残りを飛ばす。
		// 0 = 打ち切らない(既定。計測場面では利得が無く、共有メモリの増加で 6% 遅くなった — StrandHair.md §13.4)。
		float transmittanceCutoff{ 0.0f };
		// これ以上の幅(画素)の線分は捨てる(太い毛のハードウェア経路 HairThickPass が描く)。0 = 捨てない。
		float thickWidth{ 0.0f };
		// 64bit のアトミックが使える機種でも 32bit の経路(CsHairRaster32)を使う(検証用。使えない機種は常に 32bit)。
		bool force32BitAtomics{ false };
		// 被覆の計算の切り替え(HairRaster.slang の kHairExperiment* と同じビット)。製品で使うのは kCoverageApproximate だけ
		// (`r.Hair.Coverage 1` = Wu 型の線。他は計測の切り分け用で見た目が崩れる)。
		static constexpr uint32_t kCoverageApproximate{ 1u << 3 };
		uint32_t experimentFlags{ 0 };
		// 計測用: 何段目まで積むか(1 = クリア … 7 = 全部。段の番号は HairRaster.slang 冒頭)。途中で止めると出力は未定義。
		uint32_t stageLimit{ 7 };
	};

	/** 統計(uint × 16。シェーダ側 kHairStat* と同じ並び)。 */
	struct HairRasterStats final
	{
		static constexpr uint32_t kLevelEmpty{ 0xFFu };
		uint32_t entryCount{ 0 };     // 線分番号バッファへ書いた件数
		uint32_t emptyTiles{ 0 };     // 最小の割合でも収まらず空にしたタイルの数(全体の上限で空にした場合は髪のある全タイル)
		uint32_t reducedTiles{ 0 };   // 残す割合 < 1 になったタイルの数
		uint32_t globalLevel{ 0 };    // 確定した全タイル共通の段の下限(kLevelEmpty = そのフレームは髪を描かない)
		uint32_t levelTotal[8]{};     // 全タイル共通の段の下限を J にしたときの合計件数
		uint32_t earlyOutTiles{ 0 };  // 手前からの打ち切りで残りの升を飛ばしたタイルの数
		uint32_t reserved[3]{};
	};
	static_assert(sizeof(HairRasterStats) == 64);

	struct HairRasterOutput final
	{
		RGTextureHandle color{};  // HairColor(RGBA16F。rgb = α 乗算済みの色の合成 / a = 累積透過率)
		RGTextureHandle depth{};  // HairDepth(R32F。累積被覆が depthCoverage を超えた層の視点距離。超えない画素は 0)
		RGBufferHandle stats{};   // HairRasterStats(raw)
	};

	/**
	* 髪のラスタ: タイル単位の書き込み型 + 画素ごとの層(Passes/HairRaster.slang。Docs/Design/StrandHair.md §4.3〜§4.5 / §13.2)。
	* 入力は画面へ投影済みの線分と、点ごとの色。16×16 画素のタイルを 1 つのスレッドグループが受け持ち、
	* グループ共有メモリの 8 層(64bit。深度・透過率・色)へ断片を挿入してから、画素ごとに手前から合成する。
	* 64bit のアトミックが使えない機種(Device::SupportsInt64Atomics() = false)は、32bit のアトミックだけの経路を使う
	* (層は「深度の鍵 | 線分の順位」だけを持ち、色と被覆は合成で計算し直す。1 タイルの件数は 65536 まで)。
	*/
	class ZNRENDERER_API HairRasterPass final
	{
	public:
		HairRasterPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~HairRasterPass();
		HairRasterPass(const HairRasterPass&) = delete;
		HairRasterPass& operator=(const HairRasterPass&) = delete;

		/** PSO を作れたか(false なら呼び出し側は髪を描かない)。 */
		[[nodiscard]] bool IsSupported() const noexcept { return _rasterPipeline.IsValid() || _raster32Pipeline.IsValid(); }
		/** 64bit のアトミックの経路が使えるか(false = 常に 32bit の経路)。 */
		[[nodiscard]] bool SupportsWideAtomics() const noexcept { return _rasterPipeline.IsValid(); }

		/**
		* segments = HairScreenSegment の列(raw SRV で読めるバッファ)。colors = 点ごとの色(float4。無効 = 白)。
		* sceneDepth = 不透明の深度(reverse-Z。無効 = 深度判定なし)。大きさと深度の線形化は view から取る。
		*/
		[[nodiscard]] HairRasterOutput AddPass(RenderGraph& graph, const RenderView& view, RGBufferHandle segments,
			uint32_t segmentCount, RGBufferHandle colors, RGTextureHandle sceneDepth, const HairRasterSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _countPipeline{};
		rhi::PipelineHandle _budgetTilePipeline{};
		rhi::PipelineHandle _budgetGlobalPipeline{};
		rhi::PipelineHandle _allocatePipeline{};
		rhi::PipelineHandle _writePipeline{};
		rhi::PipelineHandle _rasterPipeline{};           // 64bit のアトミック(使えない機種は無効)
		rhi::PipelineHandle _rasterEarlyOutPipeline{};   // 同・手前からの打ち切りあり(transmittanceCutoff > 0)
		rhi::PipelineHandle _raster32Pipeline{};         // 32bit のアトミックだけ
		rhi::PipelineHandle _raster32EarlyOutPipeline{}; // 同・打ち切りあり
	};
}
