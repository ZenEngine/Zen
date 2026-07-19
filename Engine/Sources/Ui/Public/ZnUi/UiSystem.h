#pragma once

#include <ZnUi/UiApi.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>

#include <cstdint>
#include <memory>

namespace zen
{
	class ResourceManager;
	class UiLayoutHost;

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
		* アクション入力ハブ(合成ルートが注入。非所有・UiSystem より長生きする前提)。
		* パッドナビは nav アクションを読むだけ(ポーリングは EngineLoop の 1 箇所)。UI がフォーカスを
		* 持つ間だけ UiNav コンテキストを高 priority で積み、consume で下位(エディタカメラ)から奪う。
		*/
		void SetInputSystem(input::InputSystem* system);

	private:
		struct GamepadNav;	// ゲームパッド→navアクション変換(実装は cpp。エッジ検出+スティック閾値)

		std::unique_ptr<ui::IUiFontProvider> _fontProvider;
		std::unique_ptr<class UiInputBackend> _inputBackend;
		std::unique_ptr<GamepadNav> _gamepadNav;
		std::unique_ptr<UiLayoutHost> _layoutHost;
		ui::UiRoot _root;
		ui::UiDrawList _drawList;
		float _contentScale{ 1.0f };
	};
}
