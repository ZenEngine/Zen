#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldTransform.h>

#include <cstdint>
#include <vector>

namespace zen
{
	class World;
	class ResourceManager;

	/**
	* cooked エンティティ列('ZPFB')のヘッダ。書き手(PrefabCookHost)・読み手(PrefabInstantiator)・レベル分割
	* (WorldPartitionCook)・テストの組み立てが同じ値を使う(ここが単一の真実)。
	*
	* 形式(v5): magic:u32, version:u32, dependencyCount:u32, { low:u64, high:u64 }*, entityCount:u32,
	*   entity := localId:u64, parentLocalId:u64, index:i32, name:String, visible:u8, componentCount:u32, component*
	*   component := typeName:String, componentLocalId:u64, ( typeName == "ScriptComponent" ? scriptType:String : ), fields:bytes
	* fields は **ZTFS v2 名前キー document**(native もスクリプトも同じ。C# StructValueTaggedCodec が書き、
	* native は ReadComponentValues が読む = PIE の SceneSync と同じ読み口)。オブジェクト参照は wire ObjectRef(cooked local id)。
	* v3: スクリプト record / v4: componentLocalId / v5: native の値を C++ タグ付きバイナリ → ZTFS v2(長さ前置 = 未知型を読み飛ばせる)。
	*/
	inline constexpr uint32_t kCookedEntitiesMagic{ 0x5A504642u };
	inline constexpr uint32_t kCookedEntitiesVersion{ 5 };

	/**
	* cooked Prefab(フラット化済みのエンティティ列)を World へ実体化する。
	*
	* <b>ランタイムは merge も override も知らない</b> ── ネストと上書きは cook 済みで、ここが読むのは
	* 「エンティティ列 + コンポーネント(型名 + ZTFS v2 の値)」だけ。オーサリングの概念はエディタに閉じる。
	*
	* payload 中の id は **prefab-local**(エディタのレベル id ではない)。この関数は spawn ごとに
	* 使い捨ての local→EntityHandle マップを持つ(永続もセッション共有もしない)。
	*
	* アセット参照(mesh/material)は Guid のまま入る。**Guid→パスの解決は ResourceManager の仕事**で、
	* エディタ経路では cook-on-resolve が依存の RegisterAssetPath を先に送っている。未解決なら
	* 明示的にログして続行する(黙って白いメッシュにしない)。
	*/
	struct PrefabSpawnResult final
	{
		EntityHandle root{};                  // 最初のルート(単一ルート前提。空なら失敗)
		std::vector<EntityHandle> entities{}; // 生成した全 entity(親→子の順)
	};

	/**
	* Prefab を World へ生成する。生成後、各 entity について `World::NotifyEntityReady` が発火するので、
	* 描画 binding(WorldObserver)が自動で追従する ── Engine は Renderer を知らないままでよい。
	*
	* @param transform ルートに適用するワールド TRS(TransformComponent があれば上書きする)。
	*/
	[[nodiscard]] ZNENGINE_API PrefabSpawnResult SpawnPrefab(
		World& world,
		ResourceManager& resources,
		const ResPrefab& prefab,
		EntityHandle parent,
		const WorldTransform& transform);

	/**
	* レベル(cooked。ResLevel = PrefabProduct と同形)を World へ生成する。Prefab との違いは
	* 「親なし・ルートは複数・トランスフォームは cooked の値のまま(上書きしない)」だけ。
	* result.root は最初のルート、entities は全エンティティ(親→子の順)。
	*/
	[[nodiscard]] ZNENGINE_API PrefabSpawnResult SpawnLevel(
		World& world,
		ResourceManager& resources,
		const ResPrefab& level);

	/**
	* レベルの一部(cooked エンティティ列そのもの。World Partition のセルの塊 = Docs/Design/WorldPartition.md §14)を生成する。
	* SpawnLevel と同じ規則(親なし・cooked のトランスフォーム・local id を安定キー)。塊は同じレベルの cook から切り出したもので、
	* local id はレベル全体で一意。塊の外への参照は cook が塊へ入れない(常時常駐へ回す)ので、ここでは解決しない。
	*/
	[[nodiscard]] ZNENGINE_API PrefabSpawnResult SpawnLevelChunk(
		World& world,
		ResourceManager& resources,
		Span<const std::byte> cookedEntities);
}
