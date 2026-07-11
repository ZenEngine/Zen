#pragma once

#include <ZnUi/UiApi.h>
#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiRoot.h>

#include <cstdint>
#include <memory>

namespace zen
{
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

		/** FrameBegin: 入力キューの配送(hover/capture/focus/ジェスチャ)。Update 位相より前に呼ぶ。 */
		void DispatchInput(float deltaSeconds);

		/** binding flush → アニメ前進 → layout → (dirty時のみ)paint。viewport はバックバッファ(物理px)。 */
		void Update(float deltaSeconds, uint32_t viewportWidth, uint32_t viewportHeight);

	private:
		struct GamepadNav;	// ゲームパッド→navアクション変換(実装は cpp。エッジ検出+スティック閾値)

		std::unique_ptr<ui::IUiFontProvider> _fontProvider;
		std::unique_ptr<class UiInputBackend> _inputBackend;
		std::unique_ptr<GamepadNav> _gamepadNav;
		ui::UiRoot _root;
		ui::UiDrawList _drawList;
	};
}
