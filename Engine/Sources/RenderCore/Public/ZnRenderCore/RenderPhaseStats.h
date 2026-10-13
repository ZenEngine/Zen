#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Hal/PreprocessorHelper.h>
#include <ZnCore/Profiling/Profiler.h>
#include <cstdint>

namespace zen
{
	/**
	* 描画の CPU 内訳の区間(stats.RenderPhases N で N フレームの平均(最大)を 1 行のログへ出す。stats.FramePhases と同じ間隔の方式)。
	* stats.FramePhases の Render 位相(UiApplication::Tick から待ちを除いた CPU)の中身を区間ごとに分ける用。
	*
	* - 区間は入れ子になる: PrepareScene ⊃ CollectPrepareScene / Rt* / GiPrepareFrame、ViewBuild ⊃ CollectDraw*。
	*   GraphRecord ⊃ RtBuildTlasRecord(記録を並列にしたときはワーカー上 = 壁時計ではなく合計)。
	* - StreamBeginFrame だけは Render ではなく FramePhases の BeginFrame 位相に入る(RenderSystem::BeginRenderFrame の中)。
	* - フレームに何度も来る区間(view ごと・グラフごと)は合計し、1 フレームあたりの回数が 1 でなければ「xN」を付けて出す。
	* - どのスレッドから足してもよい(原子的に足す)。並列に走った区間の合計は壁時計を超えうる。
	* 区間の一覧と読み方の真実は Docs/Design/RenderPhaseStats.md。
	*/
	enum class RenderPhaseZone : uint8_t
	{
		PrepareScene,        // RenderPipeline::PrepareScene(scene ごとにエンジンフレーム 1 回)
		CollectPrepareScene, // CollectNode::PrepareScene(マテリアル / MPC / 肌のプロファイルの Flush・スキニング)
		RtGate,              // RayTracingNode の消費者ゲートの判定と GI の要求の処理(RayTracingScene::Update を除く)
		RtBlasSweep,         // RenderMeshSystem::BeginBlasUpdate(BLAS の回収・scratch の返却。ゲートで飛ばしたフレームも走る)
		RtRetainCheck,       // RayTracingScene の据え置きの判定(使う BLAS の印・根の公開・詰め直し・面の焼きの要求の繰り返し)
		RtCollect,           // RayTracingScene::Update の収集(インスタンス全件。RtSurfaceBakeCache::Request を含む)
		RtSurfaceBake,       // RtSurfaceBakeCache::Record(焼きのパスを積む)
		RtTable,             // TLAS の確保・シェーディング表のトランジェントへの写し・フレーム配列への写し
		RtPass,              // RayTracingSceneBuild パスを積む
		RtBuildTlasRecord,   // パスの記録時の BuildTlas(記述子への変換。記録スレッド)
		GiPrepareFrame,      // GiProbeVolume::PrepareFrame
		ViewBuild,           // RenderPipeline::Render の view の部分(PrepareScene を除く PrepareView / BuildGraph の全ノード)
		CollectDrawSerial,   // MeshFeature::CollectDrawPackets の直列部(ポインタ配列の作成と連結)
		CollectDrawParallel, // MeshFeature::CollectDrawPackets の並列部(チャンクの収集。fork-join の壁時計)
		StreamAccumulate,    // TextureStreamer::AccumulateView(view ごと)
		StreamBeginFrame,    // TextureStreamer::BeginFrame(FramePhases の BeginFrame 位相)
		UploadsFlush,        // UiRenderer: Compile 前のアップロードの Flush(窓ごと)
		GraphCompile,        // RenderGraph::Compile
		GraphRecord,         // RenderGraph::Execute のビューの実体化〜コマンド記録(並列記録の fork-join を含む)
		GraphSubmit,         // RenderGraph::Execute の提出(待ち・Submit・エピローグ・トランジェントの返却)
		MeshEndFrame,        // MeshFeature::EndFrame(全インスタンスの prevTransform 追従)
		Count
	};

	namespace RenderPhaseStats
	{
		/** 計測中か(stats.RenderPhases > 0。エンジンフレームの終わりに取り込む = フレームの途中から半端に数えない)。 */
		[[nodiscard]] ZNRENDERCORE_API bool IsEnabled() noexcept;
		/** 単調増加の時刻(秒。プロセス内の基準からの経過)。区間の始まりと終わりの差だけに使う。 */
		[[nodiscard]] ZNRENDERCORE_API double NowSeconds() noexcept;
		/** 区間の時間を足す(どのスレッドからでもよい)。countCall = false は回数に数えない(同じ区間を分けて足すとき)。 */
		ZNRENDERCORE_API void Add(RenderPhaseZone zone, double seconds, bool countCall = true) noexcept;
		/** エンジンフレームの終わり(ゲームスレッドで 1 回。EngineLoop)。N フレームごとに平均(最大)をログへ出す。 */
		ZNRENDERCORE_API void EndFrame();
		/** 区間名(ログ・テスト用)。 */
		[[nodiscard]] ZNRENDERCORE_API const char8_t* ZoneLabel(RenderPhaseZone zone) noexcept;
	}

	/** 区間のスコープ(計測していないときは時刻を読まない)。Stop で先に閉じられる(以後の破棄では足さない)。 */
	class RenderPhaseScope final
	{
	public:
		explicit RenderPhaseScope(const RenderPhaseZone zone, const bool countCall = true) noexcept
			: _zone{ zone }
			, _countCall{ countCall }
			, _active{ RenderPhaseStats::IsEnabled() }
		{
			if (_active)
			{
				_start = RenderPhaseStats::NowSeconds();
			}
		}

		~RenderPhaseScope()
		{
			Stop();
		}

		RenderPhaseScope(const RenderPhaseScope&) = delete;
		RenderPhaseScope& operator=(const RenderPhaseScope&) = delete;

		void Stop() noexcept
		{
			if (_active)
			{
				_active = false;
				RenderPhaseStats::Add(_zone, RenderPhaseStats::NowSeconds() - _start, _countCall);
			}
		}

	private:
		double _start{ 0.0 };
		RenderPhaseZone _zone;
		bool _countCall;
		bool _active;
	};
}

/**
* Tracy(ZEN_PROFILE_ZONE_NAMED)と stats.RenderPhases の区間を同じ所に置く。Tracy のゾーンはスコープに 1 つだけなので、
* 既に ZEN_PROFILE_ZONE_NAMED があるスコープでは RenderPhaseScope を直接置く。
*/
#define ZEN_RENDER_PHASE_ZONE(zone, tracyName) \
	ZEN_PROFILE_ZONE_NAMED(tracyName); \
	const ::zen::RenderPhaseScope ZEN_CONCAT(zenRenderPhaseScope, __LINE__){ zone }
