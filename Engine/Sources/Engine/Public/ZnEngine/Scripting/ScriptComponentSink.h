#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h> // 基底(per-world サブシステム)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー)
#include <ZnCore/Strings/String.h>
#include <cstddef>

namespace zen
{
	/**
	* スクリプトコンポーネントの**結線口**(World に添付する WorldSubsystem)。実装はスクリプティング
	* ホスト側(Scripting モジュール)が提供し、合成ルート(EngineLoop)が World へ添付する。
	* Engine/EditorRuntime はこの抽象だけを知る(Scripting への依存を持たない)。
	*
	* SceneSync の AttachComponent は、native TypeRegistry で解決できない型名をここへ問い合わせ、
	* スクリプト型なら ScriptComponent(データアンカー)を upsert して通知する。
	* typeName は managed 型の完全名(UTF-8)、fields は ZTFS v2 blob(managed 側が復号・適用する)。
	*
	* さらに <see cref="WorldObserver"/> でもある(実装が World を購読=ScriptComponent の直接
	* AddComponent/DestroyComponent や World::DestroyEntity でも managed インスタンスが追従する)。
	*/
	class ZNENGINE_API ScriptComponentSink : public WorldSubsystem, public WorldObserver
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(StaticTypeInfo)。ZNCLASS ではないため登録は手書き(cpp)
	public:
		~ScriptComponentSink() override = default;

		/** typeName が managed 側に存在するスクリプト型か(未接続/未ロード時は false)。 */
		[[nodiscard]] virtual bool IsScriptType(StringView typeName) const = 0;

		/**
		* アンカーを介さない直接の attach/プロパティ再送(upsert)。**テストとツール用**。エンジンの組み立て経路
		* (EntityAssembly / Prefab / SceneSync)はこれを使わない — 値はアンカー(ScriptComponent::GetFields)が運び、
		* World の通知(OnComponentAdded / OnScriptValuesChanged)で届く(Docs/Design/LevelTransition.md §2.1)。
		* fields は ZTFS v2 full document(空も可)。`anchor` = 個体の指定(無効 = その型の最初の 1 個)。
		*/
		virtual void OnScriptAttached(
			EntityHandle entity, StringView typeName, Span<const std::byte> fields, ComponentHandle anchor = {}) = 0;

		/**
		* 明示 detach(アンカー未生成のフォールバック用)。アンカー(ScriptComponent)がある場合は
		* DestroyComponent → WorldObserver 経由で自動通知されるため、通常はこれを直接呼ばない。
		*/
		virtual void OnScriptDetached(EntityHandle entity, StringView typeName, ComponentHandle anchor = {}) = 0;

		// エンティティ破棄・アンカーの追加/削除・値の置き換え・取り付けのバッチは WorldObserver(基底)の通知で追従する
		// (World::BeginAttachBatch / NotifyScriptValuesChanged)。Sink を登録していない World(Play 用)でも同じ通知が届く。

	protected:
		// 具象(ScriptHostSink 等)が World& を基底へ渡す(WorldSubsystem 契約)。
		explicit ScriptComponentSink(World& world) : WorldSubsystem{ world } {}
	};
}
