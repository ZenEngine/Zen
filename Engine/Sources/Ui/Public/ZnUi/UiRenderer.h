#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnEngine/ViewportDrawItem.h> // 合成する viewport 矩形(発行側=合成ルート/UI layout)
#include <ZnEngine/ViewportContext.h> // ViewportCaptureResult(撮影の結果の値)
#include <ZnEngine/ViewportId.h> // ViewportId(draw item と capture 要求の宛先)
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h> // LatestGpuFrameMs をインラインで引くため(完全型が要る)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnUiCore/Text/UiFontAtlas.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/String.h>
#include <unordered_map>
#include <memory>
#include <vector>

struct ImGuiContext;

namespace zen::ui
{
	class UiDrawList;
}

namespace zen
{
	class FramePacketSet;
	struct FrameResults;
	class TaskSystem;
	class UiWindow;
	class RenderGraphResourcePool;
	class ImGuiRenderer;
	class ConsoleWindow;
	class RenderGraphDebugWindow;
	class ViewportContext;
	class RenderSystem;
	class UiBatchRenderer;
	class DisplayCompositor;

	class ZNUI_API UiRenderer final : public IWindowEventListener
	{
	public:
		explicit UiRenderer(rhi::Device* device);
		~UiRenderer() override;

		void CreateViewport(UiWindow& window);

		/**
		* フレームブラケット(UE Slate の DrawWindows 相当の外枠)。UiApplication が
		* 「BeginFrame → 可視ウィンドウごとに DrawWindow → EndFrame」の順で毎フレーム呼ぶ。
		* ブラケット外での DrawWindow は禁止(終了済みリソースプールでグラフを組む事故になる)。
		*/
		/**
		* windowsToDraw = このフレームに DrawWindow を呼ぶ窓(描く順)。窓を持たない viewport の撮影(サムネイル)を相乗りさせる窓を、
		* ここから 1 つ選ぶ: オーバーレイ窓が描かれるならそれ、隠れている(エディタのタブの裏など)なら最初に描く窓。
		* 空 = どの窓も描かない(このフレームは撮れない)。
		*/
		void BeginFrame(Span<UiWindow* const> windowsToDraw = {});
		void DrawWindow(UiWindow* window);
		void EndFrame();
		/**
		* この窓の ImGui を**ゲーム側で**構築して確定する(NewFrame → 構築 → フレームの確定 → カーソル形状)。sim と描画を重ねるモードで、
		* 描画の連鎖を蹴る前に呼ぶ: UI の構築(コンソールの実行・デバッグ表示が読むゲーム側の状態)を描画スレッドで走らせない。
		* これを呼んだ窓の DrawWindow は構築を飛ばし、確定済みの draw data を記録するだけになる。呼ばなければ今までどおり DrawWindow が構築する。
		*/
		void BuildWindowUi(UiWindow* window);
		/**
		* 書き出しの済んだスクリーンショットを、登録された受け手(SetScreenshotNotifier)へ知らせる。**ゲーム側が、描画の走っていない時に呼ぶ**
		* (フレーム駆動 = 結果を配る所)。描画の連鎖は書き出して積むだけで、受け手を直接呼ばない。
		*/
		void DeliverScreenshotNotifications();

		/**
		* このフレームの描画入力(フレームパケット。所有しない)。フレーム駆動側が描画発行の直前に渡し、描画の後で null に戻す。
		* viewport の視点・寸法・scene はここからだけ読む(ゲーム側の ViewportContext を読まない)。null = viewport を描かない。
		*/
		void SetFramePackets(const FramePacketSet* packets) { _framePackets = packets; }

		/** いま設定されている全ウィンドウの draw item を out へ足す(フレームパケットの組み立てが viewport の寸法を追従させるのに使う)。 */
		void GatherViewportDrawItems(std::vector<ViewportDrawItem>& out) const;

		/**
		* 描画側が回収した viewport の撮影(完成品)を results へ移す。**描画が走っていない時に、フレーム駆動側が呼ぶ**
		* (宛先の ViewportContext への配布は DeliverFrameResults)。
		* 撮影の要求はここを通らない: ゲーム側は ViewportContext::RequestCapture に置き、Extract が CaptureRequestFramePacket へ移す。
		* 描画はパケットの要求だけを見て、その view を 1 回描いて読み戻す(窓に出ていない view はオーバーレイ窓のグラフに相乗りして描く。
		* backbuffer へは合成しない)。そのフレームに描けなかった view の要求と、読み戻し中の view への重ねての要求は捨てる(要求側が出し直す)。
		*/
		void CollectCaptureResults(FrameResults& results);

		/**
		* このフレームに合成する viewport 矩形(draw item)を**ウィンドウごと**に設定する
		* (コピー保持。リスト順=合成順)。コンポーザは item ごとにオフスクリーンへ描かせ
		* (`RenderViewport`)、その窓の backbuffer の item 矩形へ合成する。矩形は backbuffer の
		* 物理ピクセル空間。シーン(features/カメラ)は ViewportContext 側が持つ(UI は scene を
		* 所有しない)。追加ウィンドウ(プレビュー等)も「全面 1 item を発行する普通の窓」として
		* 同じ経路を通る(窓ごとの特例パスを作らない)。
		*/
		void SetViewportDrawItems(UiWindow& window, Span<const ViewportDrawItem> items);

		/** レンダラのグローバルサービス(シェーダ/ライティング PSO 等)を与える(所有しない)。上位が起動時に設定。
		* 合成 PSO のシェーダ取得と、RenderViewport への「どう描くか」の受け渡しに使う。 */
		void SetRenderSystem(RenderSystem* system) { _renderSystem = system; }

		/** 並列コマンド記録の供給元(非所有。EngineLoop が注入)。null なら RenderGraph は逐次記録。 */
		void SetTaskSystem(TaskSystem* taskSystem) { _taskSystem = taskSystem; }

		/**
		* ゲームUI(UiSystem)の記録済み DrawList を設定する(非所有)。設定すると Composite と
		* ImGui の間に GameUi パスが入り、毎フレームその内容を発行する(エディタImGuiが常に最前面)。
		*/
		void SetGameUiSource(const ui::UiDrawList* drawList) { _gameUiDrawList = drawList; }

		/**
		* このフレームのゲーム UI(オーバーレイ窓の DrawList と、窓ごとの DrawList)を値でフレームパケットへ写す
		* (GameUiFramePacket。ウィンドウごと)。**ゲーム側**(フレームパケットを組み立てる側)が、UI の paint の後に呼ぶ。
		* 以後、描画はゲーム側の UiDrawList を読まない(写した配列だけを読む)。空の DrawList は置かない。
		* フォントアトラス(FreeType)の変わったページの画素も写す(UiFontAtlasFramePacket。変わったフレームだけ)。
		*/
		void BuildGameUiFramePackets(FramePacketSet& packets);
		/**
		* 追加ウィンドウのゲームUI(UiSystem の窓サーフェス)。窓ごとの DrawList と論理→物理スケール。
		* null で解除。オーバーレイ窓(最初の窓)は SetGameUiSource/SetGameUiContentScale のまま。
		*/
		void SetWindowGameUiSource(UiWindow& window, const ui::UiDrawList* drawList, float contentScale,
			Vector2f origin = Vector2f{});

		/**
		* ゲームUIのフォントアトラス供給元(FreeTypeFontProvider。非所有。null 可)。設定すると毎フレーム
		* グラフ構築時に dirty ページを GPU へ反映し、GameUi パスのテクスチャ解決に使う。
		*/
		void SetGameUiFontAtlas(ui::IUiFontAtlasSource* source)
		{
			if (_gameUiFontAtlas != source)
			{
				_gameUiFontAtlasPagesPublished = 0; // 別のアトラス = 全ページを渡し直す
			}
			_gameUiFontAtlas = source;
		}

		/** ゲームUIのカーソル要求(ImGui が矢印のときだけ使う)。null で無効。 */
		/** ImGui フレーム内(オーバーレイ窓)で呼ぶ追加の描画フック(UiSystem の Inspector 等)。 */
		using ImGuiOverlayDraw = void (*)();
		void SetImGuiOverlayDraw(const ImGuiOverlayDraw draw) { _imguiOverlayDraw = draw; }

		/**
		* **窓ごと**の ImGui 描画フック(プレビュー窓の統計オーバーレイ等)。
		* NewFrame と Render の間に、その窓のコンテキストをカレントにして呼ばれる。
		* 窓が CreateViewport 済みであること。null を渡すと解除。
		*
		* 汎用のフックにしてあるのは、**将来 ImGui をプラグインへ切り出すときの拡張点**をここに
		* 置くため(プラグイン側が任意の UI を描けないと意味がない)。その際は
		* UiBatchRenderer が ImGuiRenderer を参照している依存(ゲーム UI → デバッグ UI)を
		* 先に切ること — そこが分離の本体で、DLL へ移すのは最後の一手。
		*
		* **DLL 境界の罠**: ImGui のカレントコンテキスト(GImGui)とアロケータ関数は
		* 「ImGui を静的リンクした**モジュールごと**」のグローバルで、DLL を跨いで共有されない。
		* UiRenderer がここで設定しても、別 DLL のフック実装から見た GImGui は null のまま
		* (= ImGui::Begin で即アクセス違反)。そのためコンテキストを引数で渡す。
		* **フック実装は先頭で ImGui::SetCurrentContext(context) を呼ぶこと**。
		* 加えて、そのモジュールでも ImGui::SetAllocatorFunctions を 1 回設定すること
		* (未設定だと ImGui 既定の malloc で確保され、Ui 側の Memory::Deallocate で解放されて
		*  ヒープが壊れる)。ImGui 公式が案内している複数 DLL 構成の作法そのもの。
		*
		* 入力は配線していない(読み取り専用オーバーレイ前提)。メイン窓以外で操作可能な ImGui が
		* 必要になったら、ImGuiInputBackend にイベントの窓 → コンテキスト解決を入れること。
		*/
		using ImGuiWindowDraw = void (*)(ImGuiContext* context, void* user);
		void SetWindowImGuiDraw(UiWindow& window, ImGuiWindowDraw draw, void* user);

		using GameUiCursorProvider = CursorShape (*)();
		void SetGameUiCursorProvider(const GameUiCursorProvider provider) { _gameUiCursorProvider = provider; }

		/**
		* ゲームUIのコンテンツスケール(論理px→物理px)。UiSystem::GetContentScale と同じ値を
		* 毎フレーム供給する(レイアウト・入力・描画で同一スケールを共有する契約)。
		*/
		void SetGameUiContentScale(const float scale) { _gameUiContentScale = scale; }

		//--- 入力は受け取らない(IWindowEventListenerのうちレンダラの関心はリサイズのみ)。
		//    キーバインドやImGui IOへの転送は InputRouter / ImGuiInputBackend が担当する。

		/** ウィンドウのリサイズにスワップチェーンを追従させる。 */
		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;

		/**
		* 次に描くフレームの合成結果(UI 込みの backbuffer)を PNG へ書き出す(TakeScreenShot コマンド)。
		* 出力先: ProjectSavedDirectory()/ScreenShots/。fileName 空ならタイムスタンプ名。
		* 書き込みは次に描くフレームの Present 直前(完了はログ+<see cref="SetScreenshotNotifier"/> のフック)。
		* window 省略 = メイン(オーバーレイ)窓。
		*/
		void RequestScreenshot(StringView fileName, const UiWindow* window = nullptr);

		/**
		* スクリーンショット保存の完了を上位へ知らせる任意フック(エディタへのトースト通知など)。
		* UI 層をエディタ層に依存させないため単純な関数ポインタで受け、結線は合成ルート(エディタ連携)が行う。
		* 書き込みの成否と保存先パスで呼ばれる(filePath は呼び出し中のみ有効なので実装側で複製すること)。
		*/
		using ScreenshotNotifier = void (*)(void* user, StringView filePath, uint32_t width, uint32_t height, bool succeeded);

		/** スクリーンショット完了通知のフックを設定する(null で解除)。プロセスに 1 つ。 */
		static void SetScreenshotNotifier(ScreenshotNotifier notifier, void* user);

		/**
		* 前回の呼び出し以降に描画スレッドが**待ちで潰した時間**(秒。frame latency ゲート+Present の合計・全窓)を
		* 返して 0 に戻す。描画位相の壁時計から引くと CPU 実作業が出る(stats.FramePhases 用)。
		*/
		double ConsumeBlockedSeconds()
		{
			const double seconds{ _blockedSeconds };
			_blockedSeconds = 0.0;
			return seconds;
		}

		/**
		* 直近に回収できた描画フレームの GPU 壁時計(ms。graphics キューの先頭→末尾のタイムスタンプ差 =
		* RenderGraphProfiler::GetLatestGpuFrameMs)。回収は BeginFrame(UiApplication::Tick の中)で行うので、
		* Tick の後に読むと「このフレームで回収した値」になる。0 = このフレームで回収できたものが無い
		* (MaxFramesInFlight 前の計測が無い・描画していない)。stats.FramePhases の [GpuFrame] 行用。
		*/
		[[nodiscard]] double LatestGpuFrameMs() const { return _profiler ? _profiler->GetLatestGpuFrameMs() : 0.0; }

	private:
		void DrawWindow_RenderThread(rhi::SwapChain* swapChain, UiWindow& window);
		void EnsureCompositePipeline();
		/**
		* 窓の表示先を決める(Docs/Design/HdrOutput.md §2): ディスプレイ情報を更新し、r.HDR.Output とディスプレイの
		* HDR 有効/無効からスワップチェーンの色空間を切り替え、ピーク・紙白を解く。バックバッファを取る前に呼ぶこと
		* (切り替えはバッファを作り直す)。
		*/
		[[nodiscard]] DisplayOutput ResolveWindowDisplayOutput(rhi::SwapChain& swapChain);
		// backbuffer(Present 状態)を同期コピーで readback し、即 PNG 書き出す(グラフ外・Present 前)。SDR 表示の窓用。
		void CaptureScreenshot(rhi::TextureHandle backBuffer);
		// 読み戻した画素(B8G8R8A8、または SDR の 10 bit の R10G10B10A2 = ConvertRgb10A2ToBgra8 で 8 bit へ)を PNG へ書き出して
		// 通知する(SDR / HDR 両経路の共通の後半)。
		void WriteScreenshotPng(const uint8_t* mapped, uint32_t rowPitch, uint32_t width, uint32_t height,
			rhi::TextureFormat format = rhi::TextureFormat::B8G8R8A8_Unorm);
		// RenderGraph の一時リソースのプール(持ち主は RenderSystem。描画は SetRenderSystem の後にしか走らない)。
		[[nodiscard]] RenderGraphResourcePool& TransientResourcePool() const;
		std::unordered_map<UiWindow*, std::unique_ptr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
		std::unique_ptr<RenderGraphProfiler> _profiler{};
		/**
		* 窓ごとの ImGui。**コンテキストは UiRenderer が所有**し、バックエンド(ImGuiRenderer)は
		* それを借りるだけ。
		*
		* 数える単位は「OS ウィンドウ = スワップチェーン」であって viewport ではない。
		* ImGui の DisplaySize と draw data はコンテキストに 1 組しかないので、別の窓へ描くには
		* 別コンテキストが要る。逆に、1 つの窓に複数の viewport を並べる経路(ViewportDrawItem)は
		* 1 コンテキストのままでよく、項目の矩形へ ImGui ウィンドウを置けば足りる。
		*
		* フォントのバイト列だけはコンテキスト間で共有する(ImGuiRenderer の SharedFontFileData)。
		* アトラスは共有しない — ImTextureData を共有すると複数バックエンドが同じテクスチャの
		* 生成要求を奪い合う。動的ラスタライズなので各アトラスは実要求分しか持たず小さい。
		*/
		struct WindowImGui final
		{
			ImGuiContext* context{ nullptr };
			std::unique_ptr<ImGuiRenderer> renderer{};
			ImGuiWindowDraw draw{ nullptr };  // その窓で呼ぶ描画フック(null = 何も描かない)
			void* drawUser{ nullptr };
			bool prebuilt{ false };           // BuildWindowUi が、このフレームの構築と確定を済ませた(DrawWindow が使って下ろす)
		};
		/** ImGui の中身の構築(呼び手がコンテキストをカレントにして NewFrame を済ませている)。 */
		void BuildImGuiContents(WindowImGui& windowImGui, bool overlay, uint32_t width, uint32_t height);
		/** 書き出しの済んだスクリーンショット(描画の連鎖が積み、ゲーム側が DeliverScreenshotNotifications で知らせる)。 */
		struct ScreenshotCompletion final
		{
			String path{};
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			bool wroteFile{ false };
		};
		std::vector<ScreenshotCompletion> _screenshotCompletions{};
		std::unordered_map<UiWindow*, WindowImGui> _windowImGui{};
		std::unique_ptr<ConsoleWindow> _console{};
		std::unique_ptr<RenderGraphDebugWindow> _renderGraphDebug{}; // rendergraph.debug の introspection パネル
		const FramePacketSet* _framePackets{ nullptr };          // このフレームの描画入力(所有しない)
		// このフレームの合成矩形(**ウィンドウごと**・発行順=合成順。毎フレーム供給)
		std::unordered_map<UiWindow*, std::vector<ViewportDrawItem>> _windowDrawItems{};
		RenderSystem* _renderSystem{ nullptr };   // レンダラのグローバルサービス(所有しない)
		TaskSystem* _taskSystem{ nullptr };       // 並列記録の供給元(所有しない)
		// エディタオーバーレイ(ImGui/console/GameUi/screenshot)を載せる窓。ImGui コンテキストは
		// プロセスに 1 個という実制約の表現(最初に CreateViewport した窓=メイン)。
		UiWindow* _overlayWindow{ nullptr };
		const UiWindow* _windowlessCaptureHost{ nullptr }; // このフレームに、窓を持たない viewport の撮影を相乗りさせる窓(BeginFrame が選ぶ)
		rhi::PipelineHandle _compositePipeline{}; // オフスクリーン→backbuffer の合成 PSO(遅延生成。B8G8R8A8)
		rhi::PipelineHandle _compositePipeline10Bit{}; // 同 R10G10B10A2(SDR の 10 bit のバックバッファ。HdrOutput.md §11)
		std::unique_ptr<DisplayCompositor> _displayCompositor{}; // HDR 表示の窓の合成と符号化(遅延生成)
		// スワップチェーンが受け付けなかった色空間(要求かディスプレイが変わるまで再試行しない)。
		std::unordered_map<const rhi::SwapChain*, rhi::SwapChainColorSpace> _rejectedColorSpaces{};

		// ゲームUI(ZnUiCore)の発行。DrawList は UiSystem 所有(非所有)、バッチレンダラは遅延生成。
		std::unique_ptr<UiBatchRenderer> _gameUi{};
		const ui::UiDrawList* _gameUiDrawList{ nullptr };
		struct WindowGameUiSource
		{
			const ui::UiDrawList* drawList{ nullptr };
			float contentScale{ 1.0f };
			Vector2f origin{};	// 論理 (0,0) を置く物理px(決めた解像度を中央へ寄せるプレビュー用)
		};
		std::unordered_map<UiWindow*, WindowGameUiSource> _windowGameUiSources{};
		ui::IUiFontAtlasSource* _gameUiFontAtlas{ nullptr };	// FreeType アトラス(非所有。読むのはゲーム側 = BuildGameUiFramePackets だけ)
		uint32_t _gameUiFontAtlasPagesPublished{ 0 };	// 描画側へ画素を渡し終えたページの数(ゲーム側の控え)
		GameUiCursorProvider _gameUiCursorProvider{ nullptr };
		ImGuiOverlayDraw _imguiOverlayDraw{ nullptr };
		std::unique_ptr<class UiFontAtlasUploader> _gameUiFontAtlasUploader{};	// 遅延生成
		float _gameUiContentScale{ 1.0f };	// 論理px→物理px(UiSystem と同値を毎フレーム供給)

		// スクリーンショット(TakeScreenShot): 次フレームの Present 直前に同期コピー→PNG 書き出し。
		String _screenshotRequestName{};
		bool _screenshotRequested{ false };
		const UiWindow* _screenshotWindow{ nullptr }; // null = オーバーレイ窓(メイン)

		double _blockedSeconds{ 0.0 }; // ConsumeBlockedSeconds 用の蓄積(frame latency 待ち+Present)

		// viewport の撮影(サムネイル生成・viewport.screenshot)。要求(CaptureRequestFramePacket)→ グラフで描画 + copy →
		// Execute の SyncPoint を控え、HarvestCompletedCaptures が fence 完了で回収する。
		struct PendingViewportCapture final
		{
			ViewportId id{ ViewportId::invalid() };
			rhi::BufferHandle readback{};
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t rowPitch{ 0 };
			rhi::TextureFormat format{ rhi::TextureFormat::B8G8R8A8_Unorm }; // 読み戻した元の形式(10 bit は回収時に BGRA8 へ)
			rhi::SyncPoint sync{};
			bool submitted{ false }; // Execute 済み(sync 有効)
		};
		std::vector<ViewportId> _capturedThisFrame{};     // このフレームに capture を積んだ(または見送った)viewport(二重に積まない)
		std::vector<PendingViewportCapture> _pendingCaptures{};

		// GPU 完了した capture を描画側(BeginFrame / EndFrame)が readback から写し取った完成品(ゲーム側は読まない。
		// フレーム駆動側が CollectCaptureResults で引き取り、宛先の ViewportContext へ配る)。
		struct CompletedViewportCapture final
		{
			ViewportId id{ ViewportId::invalid() };
			ViewportCaptureResult result{};
		};
		std::vector<CompletedViewportCapture> _harvestedCaptures{};
		/** fence 完了済みの capture を完成品の棚へ移し、readback バッファを破棄する(描画側専用)。 */
		void HarvestCompletedCaptures();
		/** この viewport の撮影が読み戻し中か、回収済みでまだ引き取られていないか(重ねての要求を捨てる = readback の多重生成を防ぐ)。 */
		[[nodiscard]] bool IsCaptureInFlight(ViewportId id) const noexcept;
	};
}
