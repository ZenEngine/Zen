#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/Entity/EntityHandle.h>

#include <vector>

namespace zen
{
	class World;

	/**
	* src(編集世界)→ dst(複製世界)の EntityHandle 対応。CloneWorld が生成順で作る対応表で、二世界 PIE の
	* per-world 状態(スクリプトの managed インスタンス等)を editor id ⇄ game id で写像するのに使う。
	* clone は挿入順が src と異なる(DFS 生成)ため、両世界で EntityHandle は一致せず、この明示表が必須。
	*/
	struct EntityHandleRemap final
	{
		EntityHandle src{}; // 編集世界(コピー元)
		EntityHandle dst{}; // 複製世界(コピー先)
	};

	/**
	* src → dst の**コンポーネント個体**の対応(複製という操作そのものが持つ対応。型や並び順から推測したものではない)。
	* 同じ Entity に同型が複数あっても個体ごとに 1 行。スクリプトの個体(アンカー)や、値の中のコンポーネント参照の写像に使う。
	*/
	struct ComponentHandleRemap final
	{
		ComponentHandle src{};
		ComponentHandle dst{};
	};

	/**
	* src World の全エンティティ(**階層 + コンポーネント値**)を dst World へ深いコピーする。
	*
	* 実装は per-component の **reflection タグ付きシリアライズ往復**(`SaveTagged`→`LoadTagged`)。全
	* ReflectedKind / Transient フィールド除外 / ResourceRef の refcount 安全代入 / Vector / ネスト struct を
	* 既存の(テスト済み)シリアライザへ委譲する = 手書き値コピーの edge case を持ち込まない。dst は空前提。
	* 生成後に全エンティティへ NotifyEntityReady を配る(描画/物理 binding が全構築後に追従)。
	*
	* 二世界 PIE の GameWorld 生成に使う(EditorWorld を play 用に複製し、play が編集世界を汚さない)。
	* 戻り値は src→dst の EntityHandle 対応表(生成順)= スクリプト等の per-world 状態の写像に使う。
	* `outComponents` = コンポーネント個体の対応表の受け取り先(要らなければ nullptr)。
	*/
	ZNENGINE_API std::vector<EntityHandleRemap> CloneWorld(
		const World& src, World& dst, std::vector<ComponentHandleRemap>* outComponents = nullptr);
}
