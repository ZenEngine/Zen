#pragma once
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/StringView.h>
#include <cstddef>
#include <vector>

namespace zen
{
	class ObjectRefTranslator; // ZnCore/Reflection/ObjectRefTranslator.h
	class Entity;
	class EntityComponent;
	class ResourceManager;
	class ScriptComponent;
	class TypeInfo;
	class World;

	/**
	* エンティティへコンポーネントを付ける/外す**唯一の入口**。
	*
	* コンテンツが World に入る経路は 2 つある(エディタ接続時の SceneSync = エンティティ単位の差分、
	* cooked = PrefabInstantiator の一括実体化)が、「型名を native/スクリプトへ振り分ける」「同型は upsert」
	* 「スクリプトは ScriptComponent アンカー + ScriptComponentSink 通知」という組み立ての規則はここ 1 か所に
	* 置き、両経路はそれを呼ぶだけにする。値の運び方(SceneSync = ZTFS v2 名前キー doc、cooked = C++ タグ付き
	* バイナリ)だけが経路ごとの差分として残る。
	*
	* 完成通知(World::NotifyEntityReady)は含めない: 呼び手が「その entity のコンポーネントが揃った」時点を
	* 知っている(cooked = 1 entity 分を読み切った後、SceneSync = エディタの EntityReady メッセージ)。
	*/

	/** 型名の振り分け結果。native と script は排他。両方 false = 未知型(呼び手は skip して寛容に扱う)。 */
	struct ComponentTypeResolution final
	{
		const TypeInfo* native{ nullptr }; // native reflection にある型
		bool script{ false };              // managed スクリプト型(World の ScriptComponentSink が知っている)

		[[nodiscard]] bool IsUnknown() const noexcept { return native == nullptr && !script; }
	};

	/** 型名 → native reflection → (無ければ)World の ScriptComponentSink に問い合わせ。 */
	[[nodiscard]] ZNENGINE_API ComponentTypeResolution ResolveComponentType(World& world, StringView typeName);

	/**
	* native コンポーネントを**新しく 1 個**生成して追加する(同じ型が既に付いていても足す = 同じ Entity に同型を複数持てる)。
	* 個体の識別はコンポーネント id / ComponentHandle。「同じ個体への再送」かどうかは**呼び出し側が id で判断する**
	* (エディタ同期 = エディタのコンポーネント id → ハンドルの対応表、cooked = record 1 個 = 個体 1 個)。生成不能なら nullptr。
	*/
	[[nodiscard]] ZNENGINE_API EntityComponent* CreateNativeComponent(Entity& entity, const TypeInfo& type);
	/**
	* ZNCLASS(DisallowMultiple) の衝突相手: `type` を足すと「同じ Entity に 1 個まで」の型が 2 個になる場合、既に付いている
	* その 1 個を返す(衝突しなければ nullptr)。CreateNativeComponent は衝突時に 2 個目を作らない。
	*/
	[[nodiscard]] ZNENGINE_API EntityComponent* FindDisallowMultipleConflict(Entity& entity, const TypeInfo& type);
	/**
	* **個体 id を持たない呼び出し側専用**の upsert: 実型一致の既存(最初の 1 個)があればそれを返し、無ければ生成する。
	* 個体を識別できる経路(エディタ同期の componentId ≠ 0 / cooked)では使わない —— 同型の 2 個目が 1 個目へ潰れる。
	*/
	[[nodiscard]] ZNENGINE_API EntityComponent* UpsertNativeComponent(Entity& entity, const TypeInfo& type);

	/**
	* ZTFS v2(名前キー)の完全 document をコンポーネントへ適用する(継承チェーンを辿り、doc にあるフィールドだけ
	* 反映。欠落=既定のまま、未知=無視)。アセット参照は型付き代入フックを通し、参照先のルート要求を
	* resources へ出す。reflection 直書きなので最後に MarkChanged する(描画は binder の flush が追従)。
	* 戻り値 false = doc が壊れている(何も適用しない)。
	*
	* `refs` = オブジェクト参照(EntityHandle / ComponentHandle)の id → ハンドル変換器。doc の中の参照は
	* wire ObjectRef(16B = entityId + componentId)。nullptr なら参照フィールドには触らない。
	*/
	ZNENGINE_API bool ApplyNamedFieldDocument(
		EntityComponent& component, const TypeInfo& type, Span<const std::byte> document, ResourceManager& resources,
		ObjectRefTranslator* refs = nullptr);

	/**
	* コンポーネントの値を ZTFS v2(名前キー)の完全 document に書き出す(<see cref="ApplyNamedFieldDocument"/> の逆)。
	* 継承チェーンの全フィールドを 1 レコードに名前 ordinal 昇順で並べる(C# StructValueTaggedCodec と同じ wire)。
	* 用途 = ランタイム → エディタの値の書き戻し(ビューポートでの編集。受け手は同じ codec で復号する)。
	*
	* 書かないもの(受け手は今の値のまま残す): オブジェクト参照(EntityHandle / ComponentHandle。実行時ハンドルを
	* 受け手の id へ戻す対応表をここは持たない)、Transient、無効な ResourceRef(単独なら省略・配列要素は Null)、未対応の種類。
	*/
	[[nodiscard]] ZNENGINE_API std::vector<std::byte> WriteNamedFieldDocument(const EntityComponent& component, const TypeInfo& type);

	/**
	* オブジェクト参照の id → 実行時ハンドルの引き当て(その場で答えを返す版。`ObjectRefTranslator` はアドレスを控えて
	* 後から書けるが、バイト列の書き換えには使えない)。実装 = cooked の spawn(`ObjectRefResolver`)/ エディタ同期。
	*/
	class ObjectRefLookup
	{
	public:
		virtual ~ObjectRefLookup() = default;
		/** 未知の id は無効ハンドル。 */
		[[nodiscard]] virtual EntityHandle FindEntity(uint64_t entityId) const = 0;
		[[nodiscard]] virtual ComponentHandle FindComponent(uint64_t componentId) const = 0;
	};

	/**
	* ZTFS v2 document の中のオブジェクト参照(wire ObjectRef = 16B { entityId, componentId })を、**その場で**
	* 実行時の値 { EntityHandle の raw, ComponentHandle の serial } へ書き換える(長さは変わらない)。
	*
	* スクリプトの値は C++ が型を知らずに managed へ素通しするので、reflection での適用(`ApplyNamedFieldDocument`)が
	* 使えない。wire で参照を見分けて id だけ差し替え、managed は届いたハンドルからラッパー / インスタンスを引く。
	* コンポーネント参照の Entity は、コンポーネントが引ければその owner を優先する。未知の id は 0(参照なし)。
	* 戻り値 false = document が壊れている(何も書き換えない)。
	*/
	ZNENGINE_API bool TranslateObjectRefsInDocument(Span<std::byte> document, const ObjectRefLookup& lookup);

	/** 実型一致のコンポーネント(最初の 1 個)を破棄する(binding の解放は WorldObserver 側)。無ければ false。個体 id を持たない呼び出し側専用。 */
	ZNENGINE_API bool DetachNativeComponent(Entity& entity, const TypeInfo& type);
	/**
	* **その個体**を破棄する(native もスクリプトのアンカーも同じ: 破棄 → WorldObserver が binding / managed を外す)。
	* その Entity に付いていなければ false。
	*/
	ZNENGINE_API bool DetachComponent(Entity& entity, ComponentHandle component);

	/**
	* スクリプトの結線: fields(ZTFS v2 blob。空 = 既定値)を**アンカー(ScriptComponent)に持たせる**。アンカーが無ければ
	* 値を入れてから追加し(OnComponentAdded)、あれば値を置き換えて World::NotifyScriptValuesChanged で知らせる。
	* managed へはこの World の通知だけで届く(購読しているのはスクリプトホスト)= World の種類や Sink の登録に依存しない
	* (Docs/Design/LevelTransition.md §2.1)。購読者の居ない運転(スクリプト無し/ヘッドレス)ではアンカーと値だけ残る。
	*
	* `anchor` = 値を送り直す相手のアンカー(**個体の指定**)。無効なら `createNew` に従う: true = 同じ型のアンカーが既に
	* あっても**新しい個体**として足す(cooked の record / エディタ同期の新しいコンポーネント id)、false = 同じ型の最初の
	* アンカーへ upsert(個体 id を持たない呼び出し側の互換)。
	*/
	/**
	* スクリプトのアンカー(ScriptComponent)だけを**新しく 1 個**足す(値はまだ空。購読者が既定値のインスタンスを作る)。
	* まとめて個体を作る経路(cooked の spawn)が、全スクリプトの個体を先に作って対応表へ登録するために使う ——
	* 値(と、その中の参照)は全個体が出来てから AttachScriptComponent(anchor 指定)で渡す。
	*/
	ZNENGINE_API ScriptComponent* CreateScriptAnchor(Entity& entity, StringView scriptType);

	ZNENGINE_API ScriptComponent* AttachScriptComponent(
		World& world, EntityHandle id, Entity& entity, StringView scriptType, Span<const std::byte> fields,
		ComponentHandle anchor = {}, bool createNew = false);

	/**
	* スクリプトの切り離し: アンカーがあれば破棄する(WorldObserver 経由で managed も外れる)。アンカーが無く
	* sink があるときだけ直接 OnScriptDetached を送る(旧状態の保険)。何もしなかったら false。
	*/
	ZNENGINE_API bool DetachScriptComponent(World& world, EntityHandle id, Entity& entity, StringView scriptType);
}
