#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <ZnCore/Functional/InplaceFunction.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Assets/ResourceId.h>

#include <cstdint>
#include <vector>

namespace zen
{
	class ResourceManager;
	class SceneSyncSubsystem;
	class World;

	/** Play の開始の段(PlaySessionSubsystem::GetStartState)。 */
	enum class PlayStartState : uint8_t
	{
		Idle,             // 要求なし(編集中)
		WaitingForScene,  // エディタからのシーン(Entity と起動構成)の受信待ち
		WaitingForAssets, // 編集中の World が参照する資産の閉包 + 物理の結線待ち(D2)
		Playing,          // 実行中
		Failed,           // 待ちの上限を超えた(理由 = GetStartFailure)。Play は始めていない
	};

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

		/**
		* Play 前に揃える物の出どころ(合成ルートが結ぶ。Docs/Design/PlayPathUnificationPlan.md D2)。設定すると、Play は
		* 「編集中の World が参照する資産の閉包が Ready」かつ「物理の結線の待ちが 0」になってから始まる(上限 = CVar
		* `play.ReadyTimeoutSeconds`。超えたら Play を始めず Failed + Error に未到着の資産名)。読めなかった資産は待たない(Warning)。
		* 未設定(テスト等)なら待たない。
		*/
		void SetReadinessSources(InplaceFunction<World*()> editorWorld, ResourceManager* resources);

		[[nodiscard]] bool IsPlaying() const noexcept { return _playing; }
		[[nodiscard]] PlayStartState GetStartState() const noexcept { return _startState; }
		/** 直近の開始の失敗理由(Failed のとき。次の開始の待ちで空に戻る)。 */
		[[nodiscard]] const String& GetStartFailure() const noexcept { return _startFailure; }

		/**
		* 実行/編集モードへの遷移要求(console `play`/`stop` と同じ pending 経路=次の FrameBegin で適用)。
		* 合成ルートが起動オプション(--play)や実行側 client の Stop 要求(Escape)をここへ結ぶ。
		*/
		void RequestPlay();
		void RequestStop();

	private:
		void ApplyPending();        // FrameBegin: console 由来の pending 遷移を適用(描画中に触らない)
		void SetPlaying(bool play); // 実際の遷移(EngineLoop へ結線したハンドラを叩く)
		/** 閉包の待ち: 揃ったら true。上限を超えたら Failed にして要求を捨てる(false)。待つ間も false。 */
		[[nodiscard]] bool PollReadiness();
		void ResetReadinessWait();

		TickScheduler& _tickScheduler;
		const SceneSyncSubsystem* _sceneSync{ nullptr }; // Play の開始待ち(シーンの受信完了)の判定。無ければ待たない
		bool _loggedWaiting{ false };                           // 待ちのログは 1 回だけ
		InplaceFunction<void()> _onEnterPlay{};
		InplaceFunction<void()> _onExitPlay{};
		bool _playing{ false };
		TickFunction _applyTick{};

		// Play 前の閉包の待ち(D2)。
		InplaceFunction<World*()> _editorWorld{};
		ResourceManager* _resources{ nullptr };
		PlayStartState _startState{ PlayStartState::Idle };
		String _startFailure{};
		bool _waiting{ false };                 // 今の Play 要求で待ちを始めた
		PlatformInstant _waitStart{};
		std::vector<ResourceId> _waitRoots{};    // 待ちの始めに集めたルート(待ちの間は集め直さない)
		uint32_t _lastLoggedPending{ 0xFFFFFFFFu }; // 待ちの進み具合のログ(件数が変わったときだけ)
	};
}
