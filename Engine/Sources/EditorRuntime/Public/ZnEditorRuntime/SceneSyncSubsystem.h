#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstdint>
#include <memory>

namespace zen
{
	class World;
	class ResourceManager;
	class RenderSceneBinder;
	class EditorLinkSubsystem;
	class SceneSyncWorldApplier;

	/**
	* エディタ⇔ランタイムのシーン同期サブシステム。エディタからの受信メッセージ
	* (SceneSync / ConsoleCommand / SetSelection)を World へ適用し、選択とギズモの連動
	* (非ドラッグ時の追従・ドラッグ中の書き戻し)まで面倒を見る。
	*
	* tick 登録: FrameBegin = 受信ポンプ(適用が積む GPU 転送が同フレームで届く位置) /
	* PreRender = ギズモ追従(entity → gizmo) / PostRender = ギズモ書き戻し(gizmo → entity)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API SceneSyncSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		SceneSyncSubsystem(EditorEngine& editor, World& world, ResourceManager& resources,
			RenderSceneBinder& renderBinding, TickScheduler& tickScheduler);
		~SceneSyncSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/** native EntityId raw → エディタ採番 id(未知は 0)。ピック結果の越境変換(picking サブシステムが使う)。 */
		[[nodiscard]] uint64_t ToEditorId(uint64_t nativeRaw) const;

	private:
		void PumpMessages();       // FrameBegin: 受信メッセージの適用
		void FollowSelection();    // PreRender: 非ドラッグ時にギズモをターゲット entity へ追従
		void WriteBackGizmoDrag(); // PostRender: ドラッグ中のギズモ transform を entity へ反映

		World& _world;
		ResourceManager& _resources;
		RenderSceneBinder& _renderBinding;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr }; // Initialize で解決(Required 依存=初期化済み保証)
		std::unique_ptr<SceneSyncWorldApplier> _applier{};
		uint64_t _gizmoTargetNative{ 0 }; // ギズモのターゲット entity(native EntityId raw。0 = 非表示)
		TickFunction _pumpTick{};
		TickFunction _gizmoFollowTick{};
		TickFunction _gizmoWriteBackTick{};
	};
}
