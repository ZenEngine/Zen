#pragma once
#include <ZnEngine/ViewportContext.h>
#include <ZnEngine/ViewportId.h>
#include <cstdint>

namespace zen
{
	class EngineViewPresentation;
	class GameViewportClient;
	class IViewportClient;
	class ResourceManager;
	class World;
	class WorldContext;
	class WorldGameClock;

	/**
	* 開発用コンソールコマンド(*Console.cpp)が操作する対象。EngineLoop が、作った時に入れ、壊す前に nullptr へ戻す。
	* コマンドは EngineLoop の中身を知らない: ここにある対象と、下の「要求」の関数だけを使う。
	*/
	struct EngineConsoleTargets final
	{
		IViewportClient* viewportClient{ nullptr };         // 編集側の client(camera.set / camera.get / camera.spin)
		GameViewportClient* gameViewportClient{ nullptr };  // Play 中だけ(camera.target / camera.cut)
		World* gameWorld{ nullptr };                        // Play 中だけ
		ViewportContextRegistry* viewports{ nullptr };      // viewport.* / gizmo.*
		ViewportId mainViewport{};
		ResourceManager* resources{ nullptr };              // asset.reload
		WorldContext* worlds{ nullptr };                    // scene.* / entity.*
		EngineViewPresentation* viewPresentation{ nullptr }; // screen.fadeout / screen.fadein
	};
	[[nodiscard]] EngineConsoleTargets& ConsoleTargets();

	//--- コマンドが受け付けた要求(PlayConsole.cpp)。コマンドの実行中に client の差し替えや破棄を始めないよう、
	//    コマンドは要求を置くだけで、EngineLoop::Tick が決まった位置で取り出して実行する。 ---

	/** 実行中のメインビューポートの所有者の切替(play.eject)。 */
	enum class PossessRequest : uint8_t { None, Possess, Eject, Toggle };
	void RequestPossess(PossessRequest request);
	/** 置かれた要求を取り出す(取り出すと None に戻る)。 */
	[[nodiscard]] PossessRequest TakePossessRequest();

	/** app.quit が呼ばれたか。 */
	[[nodiscard]] bool IsAppQuitRequested();

	/**
	* デバッグ用 Pause / Step(Docs/Design/PlayPause.md §10)。Play 中の要求は次のフレーム先頭で時計へ写す。
	* 編集中(playing = false)の Pause は「次の Play の最初のフレームで止める」予約になる(GameVerificationLoop.md §2.2)。
	*/
	void RequestGamePause(bool playing);
	void RequestGameResume();
	void RequestGameSteps(uint32_t count);
	/** 置かれた要求を時計へ写す。clock = Play 中の GameWorld の時計(編集中は nullptr = 要求を捨てる)。 */
	void ApplyGamePauseRequests(WorldGameClock* clock);

	/** camera.spin の連続回転・平行移動を 1 フレームぶん進める(CameraConsole.cpp)。 */
	void TickCameraConsole(double timeSeconds);
}
