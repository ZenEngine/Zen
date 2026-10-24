#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportId.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <cstdint>

namespace zen
{
	class World;
	class CameraDirector;

	/**
	* 実行モード(play)のビューポート操作主体。編集操作(ピック/ギズモ/自由カメラ/エディタショートカット)を
	* 一切持たない。視点は担当 World の CameraDirector(WorldCameraAttachment のメイン View)が確定した
	* CameraFrame を毎フレーム読むだけ(LateUpdate=ゲーム/物理の Update 位相の後。この client が View の
	* 唯一の消費者なので Advance もここから 1 回呼ぶ)。どのカメラを映すかは Director へ明示する
	* (ゲーム C# / Sequence / コンソール)。指定が無ければ Director が最初の CameraComponent を選ぶ。
	* source が無い間は fallback(possess 時点の視点)を維持する。
	*
	* 入力の所有者: 配送対象に載っている間、担当ビューポートへ届いた入力は全て消費する(Handled)=
	* 下流へ流さない。ゲーム側の消費者(スクリプトの入力スナップショット/ゲーム UI)は配送順で上流にいる
	* ため、ここで止めても届く。実行セッションへの要求(Stop/Eject)はキーで積み、合成ループが毎フレーム消費する。
	* 編集モードとの往復は合成ループ(EngineLoop)が ViewportClientList::Replace で行う=この client も
	* エディタ側の client も互いを知らない。スタンドアロン起動でも同じ client を使う。
	*/
	// クラス単位の export はしない(基底 IViewportClient が非 export=C4275)。Entry 等の別モジュールから
	// 呼ぶメンバ(生成/破棄・非 inline メンバ・final による直接呼び出し先)だけを個別に export する。
	class GameViewportClient final : public IViewportClient, public IWindowEventListener
	{
	public:
		/** 実行セッションへの要求(キー由来。合成ループが TryConsumePendingPlayCommand で消費する)。 */
		enum class PendingPlayCommand : uint8_t
		{
			None,
			Stop,  // Escape: 実行モードを終了して編集モードへ戻す
			Eject, // F8: 実行は続けたまま視点/入力を編集側の client へ返す(戻りは console play.eject 0)
		};

		ZNENGINE_API GameViewportClient();
		ZNENGINE_API ~GameViewportClient() override;

		/** 視点を解決する World(GameWorld)。null の間は fallback 視点のまま。所有しない。 */
		ZNENGINE_API void SetWorld(World* world);
		/** source(CameraComponent)が無い間に使う視点(possess 時点の編集側視点など)。現在の視点も同時に置き換える。 */
		ZNENGINE_API void SetFallbackCamera(const CameraState& camera);
		/** 直近の LateUpdate で Director が source を持っていたか(false=fallback 表示中)。 */
		[[nodiscard]] bool HasActiveCamera() const noexcept { return _hasActiveCamera; }
		/** 担当 World のメイン View の Director(World 未設定/添付なしは nullptr)。コンソール/診断用。 */
		[[nodiscard]] ZNENGINE_API CameraDirector* Director() const noexcept;
		/** 保留中の実行セッション要求を取り出す(1 回で消費)。 */
		[[nodiscard]] ZNENGINE_API PendingPlayCommand TryConsumePendingPlayCommand();

		// IViewportClient
		ZNENGINE_API void LateUpdate(float deltaSeconds) override;
		[[nodiscard]] CameraState& Camera() override { return _camera; }
		[[nodiscard]] const CameraState& Camera() const override { return _camera; }
		[[nodiscard]] uint32_t CameraDiscontinuitySerial() const override { return _discontinuitySerial; }
		[[nodiscard]] ViewportId Viewport() const override { return _viewportId; }
		void SetViewport(ViewportId id) override { _viewportId = id; }
		[[nodiscard]] IWindowEventListener* InputListener() override { return this; }
		ZNENGINE_API void SetInputActive(bool active) override;
		[[nodiscard]] ZNENGINE_API bool GetCameraPose(Vector3f& outPosition, float& outYawRadians,
			float& outPitchRadians, float& outFovYRadians) const override;

		// IWindowEventListener(所有者として全て消費。リサイズは無視)
		void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
		ZNENGINE_API InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		ZNENGINE_API InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		ZNENGINE_API InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override;
		ZNENGINE_API InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;

	private:
		World* _world{ nullptr };
		CameraState _camera{};
		ViewportId _viewportId{};
		bool _hasActiveCamera{ false };
		uint32_t _discontinuitySerial{ 0 }; // 直近 Frame の不連続番号(ViewportContext が消費)
		bool _inputActive{ false };
		PendingPlayCommand _pendingCommand{ PendingPlayCommand::None };
	};
}
