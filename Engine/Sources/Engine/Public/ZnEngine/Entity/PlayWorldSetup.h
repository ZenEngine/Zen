#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <ZnCore/Functional/InplaceFunction.h>

#include <vector>

namespace zen
{
	class World;

	/**
	* 実行用 World(GameWorld)を編集用 World から起こす**唯一の起動順**(合成ルート=EngineLoop とテストが共用)。
	*
	*  1. registerAndInitialize(gameWorld): per-world サブシステムを Register し Initialize まで済ませる
	*     (描画/物理/アニメ/入力…。呼び手が標準セットを決める)。
	*  2. CloneWorld(editor → game): 複製時の NotifyEntityReady が **1 で立てた全サブシステム**へ届く。
	*
	* この順序が真実である理由: WorldPhysicsAttachment / WorldAnimationAttachment はエンティティの OnEntityReady を結線要求として
	* 受け、自分の同期点で結線する(ComponentBinding.md D4。Animation::Play は結線要求の無いエンティティに対して無効ハンドルを返し、
	* 物理は剛体/キャラクターを作らない)。
	* 複製の後にサブシステムを立てると通知を取り逃し、描画だけが変更フラッシュで復旧して
	* 「絵は出るが動かない/落ちない」半死状態になる(2026-09-14 に PIE で実害)。
	*
	* BeginPlay とスクリプト移送は含めない(呼び手が前後関係を決める: BeginPlay → ScriptHost::EnterPlay)。
	* 戻り値は editor id ⇄ game id の対応表(スクリプト移送に使う)。
	*/
	[[nodiscard]] ZNENGINE_API std::vector<EntityHandleRemap> PopulatePlayWorld(
		World& gameWorld, const World& editorWorld, const InplaceFunction<void(World&)>& registerAndInitialize,
		std::vector<ComponentHandleRemap>* outComponents = nullptr);
}
