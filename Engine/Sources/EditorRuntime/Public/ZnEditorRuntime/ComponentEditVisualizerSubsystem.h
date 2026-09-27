#pragma once
#include <ZnEditorRuntime/ComponentEditVisualizer.h>
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h> // IGizmoTargetOverride
#include <ZnEngine/Entity/EntityComponent.h>   // ComponentHandle
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportId.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class EditorLinkSubsystem;
	class IViewportClient;
	class ViewportClientList;
	class World;

	/**
	* コンポーネント編集 visualizer の**枠組み**(UE の FComponentVisualizerManager 相当。Docs/Design/ComponentEditVisualizer.md)。
	* 型ごとの中身は IComponentEditVisualizer(登録簿 = ComponentEditVisualizerRegistry)で、ここは型を知らない。
	*
	* - 描画: 毎フレーム、選択中エンティティの各コンポーネントについて登録済みの visualizer の Draw を呼び、当たりを集める。
	* - クリック: EditorPickingSubsystem が GPU ピックの前に <see cref="HandleClick"/> へ渡す。当たりがあれば visualizer へ、
	*   受けたらその個体が編集対象(エンティティのピックはしない)。外れたら編集を終えて通常のピックへ。
	* - キー: Delete を <see cref="HandleKey"/> へ(編集中の visualizer が受けなければエンティティの削除)。
	* - ギズモ: 編集中は SceneSync のギズモ対象を差し替え(GetWidgetTransform の姿勢)、ドラッグの差分を HandleInputDelta へ。
	* - 書き戻し: 値を変えたら、コンポーネントを ZTFS に書き出して ComponentFieldsChangedMsg を Begin / Live / Commit で送る
	*   (エディタは汎用の受け手が Undo 1 件にまとめる)。型ごとの IPC は無い。
	*
	* tick 登録: PreRender ×1(編集対象の検証 + 描画 + 当たりの収集)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API ComponentEditVisualizerSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		ComponentEditVisualizerSubsystem(EditorEngine& editor, World& world, ViewportContextRegistry& viewports,
			ViewportClientList& viewportClients, TickScheduler& tickScheduler);
		~ComponentEditVisualizerSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/** ビューポートのクリック(押下位置 px・modifiers bit0 = Ctrl / bit1 = Shift)。受けたら true(エンティティのピックをしない)。 */
		[[nodiscard]] bool HandleClick(IViewportClient& client, float x, float y, uint8_t modifiers);
		/** 編集中の visualizer へキーを渡す。受けたら true(通常の処理をしない)。 */
		[[nodiscard]] bool HandleKey(Key key);
		/** いま個体を編集中か。 */
		[[nodiscard]] bool IsEditing() const { return ResolveEdited() != nullptr; }

	private:
		/** SceneSync へ登録する橋渡し(reflection の ZNCLASS は単一継承なので、インターフェイスは別オブジェクトで持つ)。 */
		class GizmoTarget final : public IGizmoTargetOverride
		{
		public:
			explicit GizmoTarget(ComponentEditVisualizerSubsystem& owner) noexcept : _owner{ owner } {}
			[[nodiscard]] bool OwnsGizmo() const override { return _owner.OwnsGizmo(); }
			void FollowGizmo(TransformGizmo& gizmo) override { _owner.FollowGizmo(gizmo); }
			void BeginGizmoDrag(const TransformGizmo& gizmo) override { _owner.BeginGizmoDrag(gizmo); }
			void UpdateGizmoDrag(const TransformGizmo& gizmo, bool sendLive) override { _owner.UpdateGizmoDrag(gizmo, sendLive); }
			void CommitGizmoDrag() override { _owner.CommitGizmoDrag(); }

		private:
			ComponentEditVisualizerSubsystem& _owner;
		};

		/** 集めた当たり 1 件 + 持ち主。 */
		struct CollectedProxy final
		{
			ComponentVisualizerHitProxy proxy{};
			uint64_t entity{ 0 };
			ComponentHandle component{};
			IComponentEditVisualizer* visualizer{ nullptr };
		};

		void Tick();
		void SetEdited(uint64_t entity, ComponentHandle component, IComponentEditVisualizer* visualizer);
		void EndEditing();
		/** 編集中の個体(選択から外れた・消えた・visualizer の登録が外れたなら nullptr)。 */
		[[nodiscard]] EntityComponent* ResolveEdited() const;
		[[nodiscard]] bool IsEntitySelected(uint64_t entityRaw) const;
		[[nodiscard]] bool MakeView(ViewportId viewport, GizmoFrameView& outView) const;
		/** 当たりの無いクリック(編集中 + Ctrl のときだけ visualizer の HandleWorldClick へ。物理クエリ層でワールド位置を求める)。 */
		[[nodiscard]] bool HandleWorldClick(const GizmoFrameView& view, float x, float y, uint8_t modifiers);

		[[nodiscard]] bool OwnsGizmo() const;
		void FollowGizmo(TransformGizmo& gizmo);
		void BeginGizmoDrag(const TransformGizmo& gizmo);
		void UpdateGizmoDrag(const TransformGizmo& gizmo, bool sendLive);
		void CommitGizmoDrag();

		/** 値の書き戻し(phase = GizmoTransformPhase)。fields 空 = 今の値を書き出す。 */
		void Send(const EntityComponent& component, uint8_t phase, const std::vector<std::byte>* fields = nullptr) const;

		World& _world;
		ViewportContextRegistry& _viewports;
		ViewportClientList& _viewportClients;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };
		SceneSyncSubsystem* _sceneSync{ nullptr };

		// 編集中の個体(同時に 1 個体。UE と同じ)。
		uint64_t _editedEntity{ 0 };
		ComponentHandle _editedComponent{};
		IComponentEditVisualizer* _editedVisualizer{ nullptr };

		std::vector<CollectedProxy> _proxies{};

		// ギズモ: 前フレームの姿勢(差分の基準)。
		WorldTransform _previousWidget{};
		bool _dragging{ false };
		// ドラッグ開始時の値。Begin は最初に値が変わったときに送る(動かさずに離したら何も送らない = 空の Undo を作らない)。
		std::vector<std::byte> _dragStartFields{};
		bool _dragBeganSent{ false };

		GizmoTarget _gizmoTarget{ *this };
		TickFunction _tick{};
	};
}
