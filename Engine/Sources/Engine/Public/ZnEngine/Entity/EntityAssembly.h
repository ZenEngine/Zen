#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/StringView.h>
#include <cstddef>

namespace zen
{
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
	* native コンポーネントの upsert: 実型一致の既存があればそれを返し、無ければ生成して追加する
	* (エディタは Spawn 直後と編集のたびに同じ型を送るので、重複させない)。生成不能なら nullptr。
	*/
	[[nodiscard]] ZNENGINE_API EntityComponent* UpsertNativeComponent(Entity& entity, const TypeInfo& type);

	/**
	* ZTFS v2(名前キー)の完全 document をコンポーネントへ適用する(継承チェーンを辿り、doc にあるフィールドだけ
	* 反映。欠落=既定のまま、未知=無視)。アセット参照は型付き代入フックを通し、参照先のルート要求を
	* resources へ出す。reflection 直書きなので最後に MarkChanged する(描画は binder の flush が追従)。
	* 戻り値 false = doc が壊れている(何も適用しない)。
	*/
	ZNENGINE_API bool ApplyNamedFieldDocument(
		EntityComponent& component, const TypeInfo& type, Span<const std::byte> document, ResourceManager& resources);

	/** 実型一致のコンポーネントを 1 つ破棄する(binding の解放は WorldObserver 側)。無ければ false。 */
	ZNENGINE_API bool DetachNativeComponent(Entity& entity, const TypeInfo& type);

	/**
	* スクリプトの結線: 同じ型名のアンカー(ScriptComponent)が無ければ追加し(WorldObserver の sink が既定値
	* インスタンスを作る)、World に ScriptComponentSink があれば fields(ZTFS v2 blob。空 = 既定値)を渡す。
	* sink が無い運転(スクリプト無し/ヘッドレス)ではアンカーだけ残る = レベルの事実は保たれ、振る舞いだけ無い。
	* 型の存在確認は sink に委ねる(managed はゲームアセンブリ後着でも record を保持する)。
	*/
	ZNENGINE_API ScriptComponent* AttachScriptComponent(
		World& world, EntityHandle id, Entity& entity, StringView scriptType, Span<const std::byte> fields);

	/**
	* スクリプトの切り離し: アンカーがあれば破棄する(WorldObserver 経由で managed も外れる)。アンカーが無く
	* sink があるときだけ直接 OnScriptDetached を送る(旧状態の保険)。何もしなかったら false。
	*/
	ZNENGINE_API bool DetachScriptComponent(World& world, EntityHandle id, Entity& entity, StringView scriptType);
}
