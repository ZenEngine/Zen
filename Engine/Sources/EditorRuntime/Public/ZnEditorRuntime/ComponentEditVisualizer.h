#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnAppCore/PlatformBase/InputTypes.h> // Key
#include <ZnRenderCore/DebugDrawCategory.h>
#include <ZnRenderCore/TransformGizmo.h> // GizmoFrameView / GizmoMode
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class DebugDrawQueue;
	class EntityComponent;
	class TypeInfo;
	class World;

	/**
	* 描画中に visualizer が積む**当たり**(UE のヒットプロキシ相当)。id の意味は visualizer が決める
	* (例: 上位 8bit = 種類 / 下位 = 点の番号)。当たりはワールド空間で持ち、クリックされたビューの視点で判定する
	* (4 分割のどのペインをクリックしても同じ当たりが効く)。
	*/
	struct ComponentVisualizerHitProxy final
	{
		enum class Shape : uint8_t
		{
			Point,   // a を中心とする半径 radiusPx の円(画面上)
			Segment, // a-b の線分から radiusPx 以内(画面上)
		};
		Shape shape{ Shape::Point };
		Vector3f a{};
		Vector3f b{};
		float radiusPx{ 8.0f }; // DPI 倍率は判定側が掛ける
		uint64_t id{ 0 };
	};

	/**
	* Draw に渡す描画文脈。線と箱は <see cref="Draw"/>(この World の描画シーンのキュー = そのシーンのビューにだけ出る)へ
	* 積めばよい(ショーフラグ分類は枠組みが囲む)。
	*/
	class ZNEDITORRUNTIME_API ComponentVisualizerDrawContext final
	{
	public:
		ComponentVisualizerDrawContext(const GizmoFrameView& view, float dpiScale,
			std::vector<ComponentVisualizerHitProxy>& proxies, World& world, DebugDrawQueue& draw) noexcept
			: _view{ view }, _dpiScale{ dpiScale }, _proxies{ proxies }, _world{ world }, _draw{ draw }
		{
		}

		/** 描画の基準にするビュー(フォーカス中のペイン)。 */
		[[nodiscard]] const GizmoFrameView& View() const noexcept { return _view; }
		/** 対象の World(同じ Entity の別コンポーネント = RequireComponent の相手を引くため)。 */
		[[nodiscard]] World& GetWorld() const noexcept { return _world; }
		/** 線・箱の描き先(対象 World の描画シーンのデバッグ線キュー)。 */
		[[nodiscard]] DebugDrawQueue& Draw() const noexcept { return _draw; }
		[[nodiscard]] float DpiScale() const noexcept { return _dpiScale; }
		/** 画面上 pixels(DPI 倍率込み)が、world の位置で占めるワールド長。画面一定サイズのハンドルに使う。 */
		[[nodiscard]] float PixelsToWorld(const Vector3f& world, float pixels) const noexcept
		{
			return pixels * _dpiScale * TransformGizmo::WorldPerPixel(_view, world);
		}

		void AddPointProxy(const Vector3f& world, float radiusPx, uint64_t id)
		{
			_proxies.push_back(ComponentVisualizerHitProxy{ ComponentVisualizerHitProxy::Shape::Point, world, world, radiusPx, id });
		}
		void AddSegmentProxy(const Vector3f& a, const Vector3f& b, float radiusPx, uint64_t id)
		{
			_proxies.push_back(ComponentVisualizerHitProxy{ ComponentVisualizerHitProxy::Shape::Segment, a, b, radiusPx, id });
		}

	private:
		const GizmoFrameView& _view;
		float _dpiScale{ 1.0f };
		std::vector<ComponentVisualizerHitProxy>& _proxies;
		World& _world;
		DebugDrawQueue& _draw;
	};

	/** 当たったクリック。 */
	struct ComponentVisualizerClick final
	{
		uint64_t proxyId{ 0 };
		/** Segment の当たりで、a → b のどこか(0..1)。Point は 0。 */
		float segmentT{ 0.0f };
		/** 当たった位置(ワールド。Segment は線分上の最寄り点)。 */
		Vector3f worldPosition{};
		bool ctrl{ false };
		bool shift{ false };
	};

	/**
	* 当たりの**無い**場所へのクリック(編集中の個体があり Ctrl を押しているときだけ枠組みが渡す。UE の「Add Spline Point Here」に
	* 当たる = スプラインを地形へクリックで描く)。ray = カーソルのワールドレイ、hasHit = 物理クエリ層(表示中の形状・地形)に当たった、
	* hitPosition/hitNormal = その点。
	*/
	struct ComponentVisualizerWorldClick final
	{
		Vector3f rayOrigin{};
		Vector3f rayDirection{ 0.0f, 0.0f, -1.0f };
		bool hasHit{ false };
		Vector3f hitPosition{};
		Vector3f hitNormal{ 0.0f, 1.0f, 0.0f };
		bool ctrl{ false };
		bool shift{ false };
	};

	/**
	* ギズモ 1 フレームぶんの変化(ワールド空間。UE の HandleInputDelta と同じく差分)。
	* translation = 移動量 / rotation = 回転の差(新 = rotation × 旧)/ scale = 倍率(新 = 旧 ⊙ scale)。
	*/
	struct ComponentVisualizerDelta final
	{
		GizmoMode mode{ GizmoMode::Translate };
		Vector3f translation{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity };
		Vector3f scale{ 1.0f, 1.0f, 1.0f };
	};

	/** 入力を受けた結果。Modified なら枠組みがエディタへ書き戻す(Undo 1 件)。 */
	enum class ComponentVisualizerReply : uint8_t
	{
		Unhandled, // 受けない(クリックなら通常のエンティティのピックへ)
		Handled,   // 受けた(選択を変えただけ等。値は変えていない)
		Modified,  // 受けて値を変えた
	};

	/**
	* **コンポーネント 1 型ぶんのビューポート編集**(UE の FComponentVisualizer 相当。Docs/Design/ComponentEditVisualizer.md)。
	* 選択中のエンティティが持つ対象型のコンポーネントについて、描画(ハンドル)・当たり・ギズモ・キーを受け持つ。
	* 枠組み(ComponentEditVisualizerSubsystem)が選択の追跡・クリックの判定・ギズモの差し替え・エディタへの書き戻し
	* (Begin / Live / Commit = Undo 1 件)を行うので、実装はコンポーネントの API で値を変えるだけでよい。
	*
	* - インスタンスは型ごとに 1 つ(同時に編集できるのは 1 個体)。サブ選択(どの点か等)は実装が持つ。
	*   枠組みは編集対象が変わる/外れるときに EndEditing を呼ぶ。サブ選択が今の値で無効になっていないか
	*   (Undo で点が減った等)は各メソッドで確かめること。
	* - 値はコンポーネントの setter で書く(MarkChanged を通す = 描画が追従する)。書き戻しは枠組みが
	*   コンポーネントを ZTFS に書き出して送る = 型ごとの IPC もエディタ側のコードも要らない。
	* - 登録: `ComponentEditVisualizerRegistry::Get().Register(...)`(プラグインは自分のモジュールの StartupModule で登録し、
	*   ShutdownModule で Unregister する)。
	*/
	class ZNEDITORRUNTIME_API IComponentEditVisualizer
	{
	public:
		virtual ~IComponentEditVisualizer() = default;

		/** 対象型(派生も含む = TypeInfo::IsChildOf)。 */
		[[nodiscard]] virtual const TypeInfo& TargetType() const = 0;
		/** 描画の分類(ビューポートのショーフラグで消せる口)。 */
		[[nodiscard]] virtual DebugDrawCategory Category() const = 0;

		/**
		* 毎フレーム、選択中の対象個体ごとに呼ばれる。ハンドルを DebugDraw で描き、掴める所に当たりを積む。
		* isEditing = この個体が編集対象(サブ選択の強調・接線などの追加のハンドルを出す)。
		*/
		virtual void Draw(const EntityComponent& component, const WorldTransform& world, bool isEditing,
			ComponentVisualizerDrawContext& context) = 0;

		/** 自分が積んだ当たりがクリックされた。Handled / Modified でこの個体が編集対象になる。 */
		virtual ComponentVisualizerReply HandleClick(EntityComponent& component, const WorldTransform& world,
			const ComponentVisualizerClick& click) = 0;

		/** ギズモを置く姿勢(ワールド)。false = ギズモを出さない(サブ選択が無い等)= エンティティのギズモに戻る。 */
		[[nodiscard]] virtual bool GetWidgetTransform(const EntityComponent& component, const WorldTransform& world,
			WorldTransform& outWidget) const = 0;

		/** ギズモのドラッグ中、毎フレーム。値を変えたら true。 */
		virtual bool HandleInputDelta(EntityComponent& component, const WorldTransform& world,
			const ComponentVisualizerDelta& delta) = 0;

		/**
		* 編集中の個体があるときの、当たりの無い場所への Ctrl+クリック(ComponentVisualizerWorldClick)。Modified = 値を変えた(書き戻す)。
		* Unhandled = 編集を終えて通常のピックへ。既定 = Unhandled。
		*/
		virtual ComponentVisualizerReply HandleWorldClick(EntityComponent& component, const WorldTransform& world,
			const ComponentVisualizerWorldClick& click)
		{
			(void)component;
			(void)world;
			(void)click;
			return ComponentVisualizerReply::Unhandled;
		}

		/** 編集中に押されたキー(今は Delete)。Unhandled なら通常の処理(Delete = エンティティの削除)へ。 */
		virtual ComponentVisualizerReply HandleKey(EntityComponent& component, const WorldTransform& world, Key key)
		{
			(void)component;
			(void)world;
			(void)key;
			return ComponentVisualizerReply::Unhandled;
		}

		/** 編集対象から外れた(別の場所のクリック・選択の変更・個体の消滅)。サブ選択を捨てる。 */
		virtual void EndEditing() {}
	};

	/**
	* 型 → 編集 visualizer の登録簿(**グローバル**。UE の GUnrealEd->RegisterComponentVisualizer 相当)。
	* 起動順に依存しないよう、登録はいつでもよい(枠組みは毎フレーム引く)。同じ型の二重登録は後勝ち。
	*/
	class ZNEDITORRUNTIME_API ComponentEditVisualizerRegistry final
	{
	public:
		[[nodiscard]] static ComponentEditVisualizerRegistry& Get() noexcept;

		ComponentEditVisualizerRegistry(const ComponentEditVisualizerRegistry&) = delete;
		ComponentEditVisualizerRegistry& operator=(const ComponentEditVisualizerRegistry&) = delete;

		void Register(std::unique_ptr<IComponentEditVisualizer> visualizer);
		/** 対象型で外す(プラグインの ShutdownModule)。編集中なら枠組みが次のフレームで編集を終える。 */
		void Unregister(const TypeInfo& targetType);

		/** component の型に最も近い(派生側の)visualizer。無ければ nullptr。 */
		[[nodiscard]] IComponentEditVisualizer* Find(const TypeInfo& componentType) const;
		/** まだ登録されているか(外れた visualizer は破棄済み = 触ってはいけない)。 */
		[[nodiscard]] bool Contains(const IComponentEditVisualizer* visualizer) const noexcept;

	private:
		ComponentEditVisualizerRegistry() = default;

		std::vector<std::unique_ptr<IComponentEditVisualizer>> _visualizers{};
	};

	/** エンジン標準の編集 visualizer(Spline)を登録する。枠組みの Initialize が呼ぶ(プラグインと同じ登録口)。 */
	ZNEDITORRUNTIME_API void RegisterEngineComponentEditVisualizers();
}
