#pragma once

#include <ZnUi/UiApi.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/Text/FreeTypeFontProvider.h>
#include <ZnUiCore/Text/UiFontAtlas.h>
#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/UiRoot.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class PlatformBaseApplication;
	class PlatformBaseWindow;
	class ResourceManager;
	class UiLayoutHost;
	class UiWindow;

	/**
	* 追加ウィンドウ 1 枚ぶんのゲームUI(窓 + UiRoot + DrawList)。UiSystem が所有し、閉じた窓は
	* 非表示のままプールされ次の OpenWindow で再利用される(swapchain を作り直さない)。
	*/
	struct ZNUI_API UiWindowSurface final
	{
		std::shared_ptr<UiWindow> window;
		std::unique_ptr<ui::UiRoot> root;
		ui::UiDrawList drawList;
		float contentScale{ 1.0f };
		/**
		* 決めた解像度(論理px。0 = 窓に合わせる)。設定すると、UI はこの大きさでレイアウトされ、窓に収まる倍率で
		* 中央へ寄せて描かれる(UI レイアウトエディタのプレビュー = 「1920x1080 で遊んだときの見た目」)。
		* このとき contentScale は収まる倍率 × designZoom、designOrigin は論理 (0,0) を置く物理px
		* (中央寄せ + designPan。入力の変換は持ち主の責務)。designZoom / designPan は見る側の拡大と平行移動
		* (エディタのズーム・パン。レイアウトは変えない)。
		*/
		Vector2f designSize{};
		Vector2f designOrigin{};
		float designZoom{ 1.0f };
		Vector2f designPan{};
		Vector2f clientSize{};			// 窓のクライアント領域(物理px。Update が書く)
		Vector2f lastMousePosition{};
		std::size_t generation{ 0 };	// Open のたびに進む(所有者の遅延クローズが別の再利用を閉じない)
		bool open{ false };
		bool ownsWindow{ true };	// false = AttachSurface で他者の窓に付けた面(プールに入れず、窓を隠さない)

		[[nodiscard]] PlatformBaseWindow* GetPlatformWindow() const noexcept;
	};

	namespace input
	{
		class InputSystem;
	}

	/**
	* ゲームUIのフレーム駆動(UiRoot の所有者)。
	*
	* フレーム順序(EngineLoop が呼ぶ):
	*   Update(ゲームが UiState::Set) → PreRender tick → UiSystem::Update
	*   (binding Flush → layout → dirty時のみ paint) → UiApplication::Tick(GameUiパスが DrawList を発行)。
	*
	* ImGuiコンテキスト初期化後(最初のウィンドウ生成後)に生成すること
	* (フォントプロバイダが ImGui の動的 atlas に相乗りするため)。
	*/
	class ZNUI_API UiSystem final
	{
	public:
		UiSystem();
		~UiSystem();

		UiSystem(const UiSystem&) = delete;
		UiSystem& operator=(const UiSystem&) = delete;

		[[nodiscard]] ui::UiRoot& GetRoot() noexcept { return _root; }

		/** メイン窓の画面スタック(ゲームUIレイヤーの中身。画面の出し入れはここだけ。UiFramework.md §2)。 */
		[[nodiscard]] ui::UiScreenStack& GetScreens() noexcept;

		//--- 追加ウィンドウ(A5)

		/** 新しい OS 窓を開き、content をそのゲームUIレイヤーに載せる(閉じた窓があれば再利用)。 */
		UiWindowSurface* OpenWindow(StringView title, uint32_t width, uint32_t height, std::unique_ptr<ui::UiWidget> content,
			ui::UiMountScope* owner = nullptr);	// owner を渡すとそのスコープ破棄で窓も閉じる
		/** 窓を閉じる(非表示にして内容を外す。窓はプールに残る)。 */
		void CloseWindow(UiWindowSurface& surface);

		/**
		* 他者が所有する既存の窓(エディタのプレビュー窓など)にゲームUIの面を付ける。フォント・クリップボード・
		* コマンドは本体と共有し、レイアウト/paint/描画元の登録は Update が他の追加窓と同じ経路で駆動する
		* (プレビュー側で UiRoot の駆動を二重に書かない)。窓の表示/寿命は所有者のまま。DetachSurface で外す。
		*/
		UiWindowSurface* AttachSurface(std::shared_ptr<UiWindow> window);
		/** AttachSurface で付けた面を外して破棄する(窓は隠さない)。Update の外(フレーム境界)で呼ぶこと。 */
		void DetachSurface(UiWindowSurface& surface);

		/** 生成済みの UiSystem(EngineLoop が 1 つ所有。未生成なら nullptr)。合成ルートの外(エディタ連携)から使う。 */
		[[nodiscard]] static UiSystem* GetInstance() noexcept;
		[[nodiscard]] UiWindowSurface* FindSurface(const PlatformBaseWindow& window) noexcept;
		/** 窓 → UiRoot(メイン窓なら GetRoot()、追加窓ならそのサーフェス、未知なら nullptr)。 */
		[[nodiscard]] ui::UiRoot* FindRoot(const PlatformBaseWindow& window) noexcept;
		[[nodiscard]] float GetContentScaleFor(const PlatformBaseWindow& window) const noexcept;
		[[nodiscard]] bool IsMainWindow(const PlatformBaseWindow& window) const noexcept;
		[[nodiscard]] std::size_t GetOpenWindowCount() const noexcept;
		[[nodiscard]] const std::vector<std::unique_ptr<UiWindowSurface>>& GetSurfaces() const noexcept { return _surfaces; }

		/** アプリのコマンド登録簿(全 UiRoot が共有)。 */
		[[nodiscard]] ui::UiCommandRegistry& GetCommands() noexcept { return *_commands; }

		/** Inspector Lite(ImGui)の描画(UiRenderer のオーバーレイフックから)。 */
		static void DrawInspectorOverlay();
		/** プラットフォーム層(ネイティブダイアログ等)。 */
		[[nodiscard]] PlatformBaseApplication* GetPlatformApplication() const noexcept;
		[[nodiscard]] PlatformBaseWindow* GetMainPlatformWindow() const noexcept;

		/** GameUi パスが消費する記録済み DrawList(無変化フレームは前回内容のまま)。 */
		[[nodiscard]] const ui::UiDrawList& GetDrawList() const noexcept { return _drawList; }

		/**
		* 直近 paint の viewport 合成スロット(UiViewportSlot が layout 矩形から発行・**論理px**)。
		* backbuffer 物理px 化は GetContentScale を掛けて合成ルートが行う(ViewportDrawItem の発行側責務)。
		* 無変化フレームは前回内容のまま(GetDrawList と同じ規約)。
		*/
		[[nodiscard]] Span<const ui::UiViewportSlotItem> GetViewportSlots() const noexcept
		{
			return _root.GetViewportSlots();
		}

		/** FrameBegin: 入力キューの配送(hover/capture/focus/ジェスチャ)。Update 位相より前に呼ぶ。 */
		void DispatchInput(float deltaSeconds);

		/**
		* binding flush → アニメ前進 → layout → (dirty時のみ)paint。
		* viewport はバックバッファ(物理px)、dpiScale はウィンドウのモニタDPI倍率。
		* レイアウトは論理px(物理/scale)で行われ、描画・入力が縁でスケール変換する。
		*/
		void Update(float deltaSeconds, uint32_t viewportWidth, uint32_t viewportHeight, float dpiScale);

		/**
		* このフレームの実効コンテンツスケール(論理px→物理px。DPI×`ui.scaleOverride`)。
		* 入力の物理→論理変換と、GameUi パスの論理→物理射影が同じ値を使う。
		*/
		[[nodiscard]] float GetContentScale() const noexcept { return _contentScale; }

		/**
		* マークアップ(JSON / .znasset)から UI を載せるホスト(ゲームUIレイヤー)。
		* dev のホットリロードもここが持つ(Update から毎フレーム polled)。
		*/
		[[nodiscard]] UiLayoutHost& GetLayoutHost() noexcept { return *_layoutHost; }

		/** cooked 資産(.znasset)のロード元(合成ルートが注入。非所有)。 */
		void SetResourceManager(ResourceManager* resources) noexcept;

		/**
		* フォントアトラスの供給元(FreeType バックエンド時のみ非 null)。UiRenderer へ渡すと
		* 構築時に GPU へ反映される(`ui.textBackend`)。
		*/
		[[nodiscard]] ui::IUiFontAtlasSource* GetFontAtlasSource() const noexcept { return _fontAtlasSource; }

		/** 直近のマウス位置に対する UI のカーソル形状(ImGui が要求しないとき UiRenderer が適用する)。 */
		[[nodiscard]] CursorShape GetDesiredCursor() const noexcept;

		/** 関数ポインタ経由の橋渡し(UiRenderer のカーソル provider 用。UiSystem 未生成なら矢印)。 */
		[[nodiscard]] static CursorShape GetCursorForRenderer() noexcept;

		/**
		* アクション入力ハブ(合成ルートが注入。非所有・UiSystem より長生きする前提)。
		* パッドナビは nav アクションを読むだけ(ポーリングは EngineLoop の 1 箇所)。UI がフォーカスを
		* 持つ間だけ UiNav コンテキストを高 priority で積み、consume で下位(エディタカメラ)から奪う。
		*/
		void SetInputSystem(input::InputSystem* system);

	private:
		struct GamepadNav;	// ゲームパッド→navアクション変換(実装は cpp。エッジ検出+スティック閾値)

		std::unique_ptr<ui::IUiFontProvider> _fontProvider;
		ui::IUiFontAtlasSource* _fontAtlasSource{ nullptr };	// _fontProvider が FreeType のとき同一オブジェクト
		ui::FreeTypeFontProvider* _freeTypeProvider{ nullptr };	// 統計用(非所有・同上)
		std::unique_ptr<class UiInputBackend> _inputBackend;
		std::unique_ptr<class UiClipboardBridge> _clipboard;
		std::unique_ptr<class UiWidgetInspector> _inspector;
		std::unique_ptr<ui::UiCommandRegistry> _commands;
		float _statsLogTimer{ 0.0f };
		std::unique_ptr<GamepadNav> _gamepadNav;
		std::unique_ptr<UiLayoutHost> _layoutHost;
		ui::UiRoot _root;
		ui::UiDrawList _drawList;
		float _contentScale{ 1.0f };
		std::vector<std::unique_ptr<UiWindowSurface>> _surfaces;
	};
}
