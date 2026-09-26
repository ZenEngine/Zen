#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h> // IGizmoTargetOverride
#include <ZnEngine/Entity/EntityComponent.h>   // ComponentHandle
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Spline/SplinePoint.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportId.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <vector>

namespace zen
{
	class EditorLinkSubsystem;
	class IViewportClient;
	class SplineComponent;
	class ViewportClientList;
	class World;
	struct GizmoFrameView;

	/**
	* ビューポートでスプラインの制御点と接線を掴んで動かす(Docs/Design/Spline.md §5)。UE の ComponentVisualizer の
	* 編集部分に当たる。
	*
	* - 表示: 選択中のエンティティが持つ SplineComponent の点を画面一定サイズの箱で、選んだ点の入/出の接線を
	*   線 + 先端の箱で描く(曲線そのものは Engine の SplineVisualizer)。ショーフラグ「スプライン」で消える。
	* - 選択: ビューポートのクリックを EditorPickingSubsystem が先にこちらへ渡す(<see cref="HandleClick"/>)。
	*   ハンドルに当たればそれを選び、エンティティのピックはしない。外れたらハンドルの選択を解いて通常のピックへ。
	*   Ctrl+クリックが曲線に当たったらそこへ点を足す。
	* - 操作: ハンドルを選んでいる間は SceneSync のギズモ対象を差し替え(IGizmoTargetOverride を内部の橋渡しで登録)、ギズモで動かす。
	*   点 = 移動は位置、回転/スケールは接線(ギズモの空間 = エンティティの回転)。接線の先端 = 移動で接線を引く。
	*   Auto の点の接線を動かすと Curve になる(Curve は入と出がそろって動く・CurveBreak は片側だけ)。
	* - Delete: 点を選んでいれば(エンティティではなく)その点を消す(2 点未満にはしない)。
	* - 書き戻し: 点列の全量を SplinePointsChangedMsg で Begin / Live(間引き)/ Commit の 3 相で送る
	*   (エディタが Undo 1 件にまとめる。TransformChangedMsg と同じ契約)。
	*
	* tick 登録: PreRender ×1(選択の検証 + ハンドル描画)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API SplineEditSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		/** 掴んでいるハンドルの種類。 */
		enum class HandleKind : uint8_t
		{
			Point,
			ArriveTangent,
			LeaveTangent,
		};

		SplineEditSubsystem(EditorEngine& editor, World& world, ViewportContextRegistry& viewports,
			ViewportClientList& viewportClients, TickScheduler& tickScheduler);
		~SplineEditSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/**
		* ビューポートのクリック(押下位置 px・modifiers bit0 = Ctrl)。選択中スプラインのハンドルに当たれば選んで true
		* (呼び出し側はエンティティのピックをしない)。Ctrl で曲線に当たれば点を足して true。外れたら選択を解いて false。
		*/
		[[nodiscard]] bool HandleClick(IViewportClient& client, float x, float y, uint8_t modifiers);
		/** 点を選んでいればそれを消して true(Delete キー。エンティティの削除より優先)。 */
		[[nodiscard]] bool DeleteSelectedPoint();
		/** いまハンドルを選んでいるか。 */
		[[nodiscard]] bool HasSelectedHandle() const { return ResolveSelected() != nullptr; }

		//--- ギズモ対象の差し替え(SceneSync から GizmoTarget 経由で呼ばれる。意味は IGizmoTargetOverride と同じ)
		void FollowGizmo(TransformGizmo& gizmo);
		void BeginGizmoDrag(const TransformGizmo& gizmo);
		void UpdateGizmoDrag(const TransformGizmo& gizmo, bool sendLive);
		void CommitGizmoDrag();

	private:
		/** SceneSync へ登録する橋渡し(reflection の ZNCLASS は単一継承なので、インターフェイスは別オブジェクトで持つ)。 */
		class GizmoTarget final : public IGizmoTargetOverride
		{
		public:
			explicit GizmoTarget(SplineEditSubsystem& owner) noexcept : _owner{ owner } {}
			[[nodiscard]] bool OwnsGizmo() const override { return _owner.HasSelectedHandle(); }
			void FollowGizmo(TransformGizmo& gizmo) override { _owner.FollowGizmo(gizmo); }
			void BeginGizmoDrag(const TransformGizmo& gizmo) override { _owner.BeginGizmoDrag(gizmo); }
			void UpdateGizmoDrag(const TransformGizmo& gizmo, bool sendLive) override { _owner.UpdateGizmoDrag(gizmo, sendLive); }
			void CommitGizmoDrag() override { _owner.CommitGizmoDrag(); }

		private:
			SplineEditSubsystem& _owner;
		};

		struct Selection final
		{
			uint64_t entity{ 0 };          // native EntityHandle raw
			ComponentHandle component{};   // 同じ Entity に Spline が複数あっても個体で持つ
			uint32_t point{ 0 };
			HandleKind kind{ HandleKind::Point };
		};

		void Tick();
		void DrawHandles(const GizmoFrameView* view);
		/** 選択が今も有効なら対象、無効なら nullptr(選択 entity から外れた・点が消えた等)。 */
		[[nodiscard]] SplineComponent* ResolveSelected() const;
		[[nodiscard]] bool IsEntitySelected(uint64_t entityRaw) const;
		/** 選択中エンティティのスプラインを列挙する(同じ Entity の複数個体も)。 */
		template<typename F>
		void ForEachSelectedSpline(F&& fn) const;
		/** client の視点(描かれている絵と同じカメラ)。取れなければ false。 */
		[[nodiscard]] bool MakeView(ViewportId viewport, GizmoFrameView& outView) const;
		[[nodiscard]] Vector3f HandleWorldPosition(const SplineComponent& spline, const WorldTransform& world,
			uint32_t point, HandleKind kind) const;
		void Send(const SplineComponent& spline, uint8_t phase) const;

		World& _world;
		ViewportContextRegistry& _viewports;
		ViewportClientList& _viewportClients;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };
		SceneSyncSubsystem* _sceneSync{ nullptr };

		bool _hasSelection{ false };
		Selection _selection{};

		// ギズモ: FollowGizmo で合わせた姿勢(ドラッグ中は据え置き = 開始姿勢になる)。
		WorldTransform _followPose{};
		// ドラッグ: 開始時の点列(毎フレームここから作り直す = 誤差を積まない)と、開始時のエンティティのワールド TRS。
		bool _dragging{ false };
		std::vector<SplinePoint> _dragStartPoints{};
		Vector3f _dragStartArrive{};  // 選んだ点の確定済み接線(Auto は計算値)
		Vector3f _dragStartLeave{};
		WorldTransform _dragEntityWorld{};

		GizmoTarget _gizmoTarget{ *this };
		TickFunction _tick{};
	};
}
