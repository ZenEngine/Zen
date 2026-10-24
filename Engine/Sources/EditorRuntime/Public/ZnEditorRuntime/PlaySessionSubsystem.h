#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <ZnCore/Functional/InplaceFunction.h>

namespace zen
{
	class SceneSyncSubsystem;

	/**
	* 実行モード(play)/編集モード(edit)の切り替えを統括するサブシステム。UE の UEditorEngine PIE /
	* O3DE の GameEntityContext と同じ locus = **エディタ側の統括者**であり、基底の EngineLoop は play を
	* 知らない(EngineLoop は「どの World が Active か」を Tick で読むだけ)。console `play`/`stop`
	* (将来はエディタ ▶/■ の IPC)で遷移し、対象 World の per-world サブシステムへ BeginPlay/EndPlay を配る
	* (スクリプトの play-mode も ScriptComponentSink::BeginPlay/EndPlay が追従=UWorld::BeginPlay 相当)。
	*
	* 現段階は EditorWorld の per-world サブシステムへ直接 BeginPlay/EndPlay(= 旧 EngineLoop::ApplyPlayMode を
	* 正しい locus へ移しただけ)。二世界 PIE では play で GameWorld を生成/複製し、その World のサブシステムへ
	* BeginPlay、Active/カメラを切り替える(後続。GameWorld クローンとセット)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API PlaySessionSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		PlaySessionSubsystem(EditorEngine& editor, TickScheduler& tickScheduler);
		~PlaySessionSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/**
		* 実行/編集モードの機構を結線する(合成ルート=Launcher が EngineLoop::EnterPlay/ExitPlay へ結ぶ)。
		* EditorRuntime→Entry の逆依存を作らないためのコールバック(mesh preview handlers と同じ手口)。
		*/
		void SetPlayHandlers(InplaceFunction<void()> onEnterPlay, InplaceFunction<void()> onExitPlay);

		[[nodiscard]] bool IsPlaying() const noexcept { return _playing; }

		/**
		* 実行/編集モードへの遷移要求(console `play`/`stop` と同じ pending 経路=次の FrameBegin で適用)。
		* 合成ルートが起動オプション(--play)や実行側 client の Stop 要求(Escape)をここへ結ぶ。
		*/
		void RequestPlay();
		void RequestStop();

	private:
		void ApplyPending();        // FrameBegin: console 由来の pending 遷移を適用(描画中に触らない)
		void SetPlaying(bool play); // 実際の遷移(EngineLoop へ結線したハンドラを叩く)

		TickScheduler& _tickScheduler;
		const SceneSyncSubsystem* _sceneSync{ nullptr }; // Play の開始待ち(シーンの受信完了)の判定。無ければ待たない
		bool _loggedWaiting{ false };                           // 待ちのログは 1 回だけ
		InplaceFunction<void()> _onEnterPlay{};
		InplaceFunction<void()> _onExitPlay{};
		bool _playing{ false };
		TickFunction _applyTick{};
	};
}
