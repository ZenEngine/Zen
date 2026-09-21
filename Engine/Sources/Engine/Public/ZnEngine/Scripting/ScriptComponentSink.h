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
		* attach/プロパティ再送(upsert)。fields は ZTFS v2 full document(空も可)。
		* `anchor` = このスクリプト個体のアンカー(ScriptComponent)。**個体はアンカーで識別する** —— 同じ Entity に同じ
		* スクリプト型が複数付いていても取り違えない。無効(既定)= 「その型の最初の 1 個」(アンカーを持たない呼び出し側の互換)。
		*/
		virtual void OnScriptAttached(
			EntityHandle entity, StringView typeName, Span<const std::byte> fields, ComponentHandle anchor = {}) = 0;

		/**
		* 明示 detach(アンカー未生成のフォールバック用)。アンカー(ScriptComponent)がある場合は
		* DestroyComponent → WorldObserver 経由で自動通知されるため、通常はこれを直接呼ばない。
		*/
		virtual void OnScriptDetached(EntityHandle entity, StringView typeName, ComponentHandle anchor = {}) = 0;

		/**
		* attach バッチ。begin〜end の間に取り付いたスクリプトは、インスタンスの生成と値の適用までで止め、ライフサイクル
		* (取り付け完了の通知・有効化)は end でまとめて呼ぶ = スクリプトの初期化コードに「参照先がまだ居ない途中の状態」を
		* 見せない。まとめて個体を作る経路(cooked の spawn / エディタのスナップショット / 二世界 PIE)が括る。入れ子可。
		* 既定は何もしない(スクリプト無しの運転 / テスト用の sink)。
		*/
		virtual void BeginAttachBatch() {}
		virtual void EndAttachBatch() {}

		// エンティティ破棄・アンカーの追加/削除は WorldObserver(基底)の通知で追従する。

	protected:
		// 具象(ScriptHostSink 等)が World& を基底へ渡す(WorldSubsystem 契約)。
		explicit ScriptComponentSink(World& world) : WorldSubsystem{ world } {}
	};
}
