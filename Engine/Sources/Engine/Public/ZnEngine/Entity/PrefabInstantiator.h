#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldTransform.h>

#include <vector>

namespace zen
{
	class World;
	class ResourceManager;

	/**
	* cooked Prefab(フラット化済みのエンティティ列)を World へ実体化する。
	*
	* <b>ランタイムは merge も override も知らない</b> ── ネストと上書きは cook 済みで、ここが読むのは
	* 「エンティティ列 + コンポーネント(型名 + タグ付きバイナリ)」だけ。オーサリングの概念はエディタに閉じる。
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
}
