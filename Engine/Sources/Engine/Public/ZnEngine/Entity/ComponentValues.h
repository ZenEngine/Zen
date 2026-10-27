#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class ObjectRefTranslator; // ZnCore/Reflection/ObjectRefTranslator.h(書く向き = ハンドル → id)
	class ResourceManager;
	class TypeInfo;

	/**
	* 部品の値を**読む / 書く**唯一の入口(Docs/Design/EntityCreationAndValues.md)。Entity を**作る**入口
	* (`World::CreateEntity` / `Entity::CreateComponent`)とは別の部品で、UE の `FArchive`(+ プロパティタグ)/
	* Unity の SerializedFile にあたる。値の形式は 1 つ = ZTFS v2 名前キー document(C# `StructValueTaggedCodec` と同じ wire)。
	* エディタ同期・cooked の実体化・cook の検証 / レベル分割が全部これを通る(経路ごとの読み口を作らない = #54 の再発防止)。
	*/

	/**
	* オブジェクト参照の id → 実行時ハンドルの引き当て(読む向き)。id の意味は供給元が決める(エディタのセッション id /
	* cooked local id / 複製元のハンドル)。未知の id は無効ハンドル(= 参照なし)。
	*/
	class ObjectRefLookup
	{
	public:
		virtual ~ObjectRefLookup() = default;
		[[nodiscard]] virtual EntityHandle FindEntity(uint64_t entityId) const = 0;
		/** componentId は 1 つの id 空間の中で一意(引くのはこれだけで足りる)。entityId は wire 上の持ち主(記録する側・診断用)。 */
		[[nodiscard]] virtual ComponentHandle FindComponent(uint64_t entityId, uint64_t componentId) const = 0;
	};

	/** 値を読むときの供給元の事情(経路で違ってよいのはここだけ)。 */
	struct ComponentValueSource final
	{
		/** オブジェクト参照の引き当て。null = 参照フィールドには触らない。 */
		const ObjectRefLookup* refs{ nullptr };
		/**
		* アセット参照のルート要求先。ライブ World(エディタ同期)= 要求する / cooked = null(閉包は ImportMap が運ぶ。
		* 依存側から要求すると ImportMap 欠落の cook バグを偶然補って隠す)。
		*/
		ResourceManager* rootRequests{ nullptr };
	};

	/**
	* `object`(`type` の実体)へ document の値を入れる。document にあるフィールドだけ(欠落 = 今の値のまま・未知 = 無視)。
	*  - スクリプトのアンカー(`ScriptComponent`)は値が不透明(復号は managed)なので、中のオブジェクト参照だけ実行時ハンドルへ
	*    書き換えて持たせ、World に属していれば `NotifyScriptValuesChanged` で知らせる。
	*  - `EntityComponent` 派生は最後に `MarkChanged`(reflection 直書きでセッターを通らないため。World 未所属なら no-op)。
	* 戻り値 false = document が壊れている(何も適用しない)。参照を先に引けるよう、呼び手は「全部作ってから読む」順にする。
	*/
	ZNENGINE_API bool ReadComponentValues(
		void* object, const TypeInfo& type, Span<const std::byte> document, const ComponentValueSource& source = {});

	/**
	* `object`(`type` の実体)の値を document に書く(ReadComponentValues の逆)。継承チェーンの全フィールドを名前 ordinal 昇順で
	* (Transient は書かない)。`refs` があればオブジェクト参照も id で書く(cooked を組むテスト・ツール)。無ければ参照は書かない
	* (受け手は今の値のまま = 実行時ハンドルを id として運ばない)。スクリプトのアンカーは持っている document をそのまま返す。
	*/
	[[nodiscard]] ZNENGINE_API std::vector<std::byte> WriteComponentValues(
		const void* object, const TypeInfo& type, ObjectRefTranslator* refs = nullptr);

	/** 型付きの短縮形(`T::StaticTypeInfo()`)。 */
	template<typename T>
	[[nodiscard]] std::vector<std::byte> WriteComponentValues(const T& object, ObjectRefTranslator* refs = nullptr)
	{
		return WriteComponentValues(static_cast<const void*>(&object), T::StaticTypeInfo(), refs);
	}
}
