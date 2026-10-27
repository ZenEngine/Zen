#pragma once
#include <ZnEditorRuntime/EditorLinkSubsystem.h> // GizmoTransformPhase(送信フェーズ)
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace zen
{
	class World;
	class ResourceManager;
	class RenderSceneBinder;
	class SceneSyncWorldApplier;
	class TransformComponent;
	class TransformGizmo;
	class Entity;
	struct ComponentHandle;

	/**
	* ギズモの対象を entity 以外(スプラインの制御点など、コンポーネントの中の一部)へ差し替える口。
	* 登録した側が <see cref="OwnsGizmo"/> = true を返す間、SceneSync は選択 entity への追従と書き戻しをやめ、
	* 非ドラッグ時の追従とドラッグの 3 相(Begin / Update / Commit)をこちらへ回す。ドラッグの持ち主は
	* 立ち上がりで決まり、途中で OwnsGizmo が変わっても立ち下がりまで同じ側へ回す。
	*/
	class IGizmoTargetOverride
	{
	public:
		virtual ~IGizmoTargetOverride() = default;

		[[nodiscard]] virtual bool OwnsGizmo() const = 0;
		/** 非ドラッグ時(PreRender・ギズモ Update の前): ギズモの姿勢を対象へ合わせる。 */
		virtual void FollowGizmo(TransformGizmo& gizmo) = 0;
		/** ドラッグ立ち上がり(PostRender): 操作前の値を控えて Begin を送る。gizmo は開始姿勢から 1 フレーム進んでいる。 */
		virtual void BeginGizmoDrag(const TransformGizmo& gizmo) = 0;
		/** ドラッグ中(PostRender): ギズモの姿勢を対象へ書き戻す。sendLive = エディタへのライブ送信の間引きの番。 */
		virtual void UpdateGizmoDrag(const TransformGizmo& gizmo, bool sendLive) = 0;
		/** ドラッグ立ち下がり: 確定値の Commit を送る。 */
		virtual void CommitGizmoDrag() = 0;
	};

	/**
	* エディタ⇔ランタイムのシーン同期サブシステム。エディタからの受信メッセージ
	* (SceneSync / ConsoleCommand / SetSelection)を World へ適用し、選択とギズモの連動
	* (非ドラッグ時の追従・ドラッグ中の書き戻し)まで面倒を見る。
	*
	* tick 登録: FrameBegin = 受信ポンプ(適用が積む GPU 転送が同フレームで届く位置) /
	* PreRender = ギズモ追従(entity → gizmo) / PostRender = ギズモ書き戻し(gizmo → entity)。
	*/
	struct Guid;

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

		/** native EntityHandle raw → エディタ採番 id(未知は 0)。ピック結果の越境変換(picking サブシステムが使う)。 */
		[[nodiscard]] uint64_t ToEditorId(uint64_t nativeRaw) const;
		/** 実行時コンポーネント → エディタのコンポーネント id(未知は 0)。ビューポート編集の書き戻し先。 */
		[[nodiscard]] uint64_t ToEditorComponentId(ComponentHandle component) const;

		/** ギズモ対象の差し替え口を登録する(nullptr で外す)。登録側は自分の Deinitialize で外すこと。 */
		void SetGizmoTargetOverride(IGizmoTargetOverride* gizmoOverride) noexcept { _gizmoOverride = gizmoOverride; }

		/**
		* 現在の選択セットのワールド空間 AABB を求め、中心と包含球半径を返す(F キーの「選択をフレーム」用)。
		* メッシュを持つ entity はローカル AABB をワールドへ変換して合成し、持たない(未解決含む)entity は
		* その位置(ワールド translation)を点として含める。選択が空/対象が解決できない場合は false。
		*/
		[[nodiscard]] bool ComputeSelectionBounds(Vector3f& outCenter, float& outRadius) const;
		/** 選択セット(native raw = EntityHandle の値。エディタから届いた順)。地形ブラシの対象選びなどが読む。 */
		[[nodiscard]] Span<const uint64_t> SelectedEntities() const noexcept
		{
			return Span<const uint64_t>{ _selectedNatives.data(), _selectedNatives.size() };
		}

		/**
		* 選択セットを「床」へスナップする(End キー)。対象は Transform を持ち選択済み祖先が居ない entity
		* (ギズモのドラッグ対象と同じ集合)。床は World の物理(WorldPhysicsAttachment::CastRay。編集中も静的ボディは立っている)へ、対象の上端から
		* 真下へ複数本のレイを落として求める(選択とその子孫は除外・表示中のみ)。クエリ層が無い(ヘッドレス)
		* 場合は地形高さ場+静的メッシュ AABB の近似へ退避する。直下に何も無ければその対象は動かさない。
		* 書き戻しはギズモ操作と同じ Begin/Commit 送信(エディタ側で 1 Undo)。移動した件数を返す。
		*/
		uint32_t SnapSelectionToFloor();

		/**
		* Play を始めてよいか(Docs/Design/GameFramework.md §4 の 0)。エディタと接続していれば、シーンのスナップショット
		* (Begin..End。起動構成を含む)を受け終えているときだけ true。接続していなければ常に true(スタンドアロン)。
		* 「Experience 未指定」と「起動構成がまだ届いていない」を区別するための判定。
		*/
		[[nodiscard]] bool IsReadyForPlay() const noexcept;

		/**
		* エディタからシーンを受け取る立場か(接続中で、このランタイムがエディタのシーンを映す)。true の間は、資産の場所
		* (RegisterAssetPath)が cook-on-resolve で後から届く = Play 前の閉包の待ちは「場所の未着」を待つ(PlayPathUnificationPlan.md D2)。
		*/
		[[nodiscard]] bool ReceivesSceneFromEditor() const noexcept;

	private:
		void RegisterMessageHandlers();             // Initialize: 自分が扱うメッセージ型を dispatcher へ登録
		void ApplySelection(Span<const uint64_t> editorIds); // 選択セット適用(アウトライン+ギズモアンカー)
		void PumpMessages();                        // FrameBegin: 受信キュー drain → 登録ハンドラへ配送
		void FollowSelection();                     // PreRender: 非ドラッグ時にギズモをターゲット entity へ追従
		void WriteBackGizmoDrag(float deltaSeconds); // PostRender: ギズモ transform を entity へ反映 + エディタへ書き戻し

		/** entity の祖先に選択済みが居るか(親が動けば子は追従する=二重適用の防止に使う)。 */
		[[nodiscard]] bool HasSelectedAncestor(const Entity& entity) const;

		void BeginGizmoDrag();  // ドラッグ立ち上がり: 対象セットの捕捉 + Begin 送信
		void CommitGizmoDrag(); // ドラッグ立ち下がり: 全対象の Commit 送信
		void SyncGizmoState();  // PreRender: 共有状態(mode/space)の双方向 LWW 同期(保留適用+変化検出送信)

		/** 指定 entity のローカル TRS をエディタへ送る(ギズモ操作の Begin/Live/Commit)。 */
		void SendGizmoTransform(
			uint64_t nativeRaw, const TransformComponent& transform, GizmoTransformPhase phase) const;

		World& _world;
		ResourceManager& _resources;
		RenderSceneBinder& _renderBinding;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr }; // Initialize で解決(Required 依存=初期化済み保証)
		std::unique_ptr<SceneSyncWorldApplier> _applier{};
		bool _snapshotComplete{ false }; // スナップショットを End まで受け終えたか(Begin で false に戻る)
		uint64_t _gizmoTargetNative{ 0 };          // ギズモのアンカー entity(native raw。0 = 非表示)
		std::vector<uint64_t> _selectedNatives{};  // 選択セット全体(native raw。複数選択ドラッグの対象)

		// ドラッグ対象 1 件(選択セットのうち Transform を持ち、選択済み祖先が居ないもの)。
		// ギズモはアンカー 1 個だが、書き戻しは対象全員に「ギズモ開始姿勢からの相対」を適用する。
		struct GizmoDragEntry final
		{
			uint64_t native{ 0 };
			WorldTransform relativeToGizmo{}; // ドラッグ開始時の「ギズモ空間でのローカル TRS」
		};
		std::vector<GizmoDragEntry> _dragEntries{};

		// ギズモにドラッグ開始/終了の通知 API が無いので、前フレームとの比較で立ち上がり/立ち下がりを見る。
		bool _wasGizmoDragging{ false };

		IGizmoTargetOverride* _gizmoOverride{ nullptr }; // ギズモ対象の差し替え(スプラインの点など)
		bool _overrideOwnedGizmo{ false };               // 前フレームで差し替え側がギズモを持っていたか(手放した瞬間に表示を戻す)
		bool _overrideDragging{ false };                 // 今のドラッグの持ち主が差し替え側か(立ち上がりで確定)
		float _liveSendAccumulator{ 0.0f }; // ドラッグ中のライブ送信の間引き(秒)

		// ギズモ共有状態(mode/space)の双方向 LWW 同期。ローカル変更(W/E/R/X・コンソール)は
		// 「最後に送受した値」との差分で検出して送る。エディタからの適用がドラッグ中に来たら保留し、
		// ドラッグ終了後に適用する(TransformGizmo は操作中の変更を拒否するため)。
		uint8_t _lastGizmoMode{ 0 };
		uint8_t _lastGizmoSpace{ 0 };
		bool _hasPendingGizmoState{ false };
		uint8_t _pendingGizmoMode{ 0 };
		uint8_t _pendingGizmoSpace{ 0 };
		// カメラ速度段階(CVar camera.speed)の変化検出 → CameraSpeedChangedMsg。エディタ → ランタイム便は
		// console command なので保留は不要(CVar 直書き)。初期値 = CVar 既定と一致させ、起動直後に送らない。
		uint8_t _lastCameraSpeed{ 4 };

		TickFunction _pumpTick{};
		TickFunction _gizmoFollowTick{};
		TickFunction _gizmoWriteBackTick{};
	};
}
