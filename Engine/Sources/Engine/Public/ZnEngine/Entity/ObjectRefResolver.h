#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/ComponentValues.h> // ObjectRefLookup
#include <ZnEngine/Entity/EntityComponent.h> // ComponentHandle
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Reflection/ObjectRefTranslator.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	/**
	* `ObjectRefTranslator` の標準実装: **id ⇔ ハンドルの対応表 + 後追い解決**。
	*
	* 参照プロパティ(`EntityHandle` / `ComponentHandle` / `TComponentHandle<T>`)は、シリアライズの境界でだけ id に
	* なる(`Docs/Design/EntityReference.md` §2)。id の意味は文脈が決める:
	*   - cooked の spawn     : cooked local id(`PrefabInstantiator`)
	*   - World の複製(PIE)  : 複製元のハンドル値(`CloneWorld`)
	*   - エディタ同期         : エディタのセッション id
	*
	* **読み込み**: 参照先が参照元より後に生成されることがあるので、読んだ時点では解決せず、ハンドルのアドレスと id を
	* 控える。全部生成して `Register*` し終えてから `ResolvePending()` で一括して書き込む。見つからない id のハンドルは
	* 無効のまま残る。控えたアドレスは、対象オブジェクトの動的配列を伸縮するまで有効 = **読み込みと解決の間に
	* 対象を書き換えないこと**。
	*
	* **書き出し**: `Register*` した対応を逆引きする。登録の無いハンドルは id 0(無効)。
	*/
	// クラス単位で export しない(基底が header-only のインターフェース・メンバが std コンテナ = C4275/C4251)。関数単位で出す。
	class ObjectRefResolver final : public ObjectRefTranslator, public ObjectRefLookup
	{
	public:
		/** id → ハンドルの対応を登録する(書き出し用の逆引きも同時に張る)。id 0 / 無効ハンドルは無視。 */
		ZNENGINE_API void RegisterEntity(uint64_t entityId, EntityHandle handle);
		ZNENGINE_API void RegisterComponent(uint64_t componentId, ComponentHandle handle);

		/** 控えた参照を解決して書き込む。戻り値 = 解決できなかった(id が未登録の)参照の数。控えは空になる。 */
		ZNENGINE_API uint32_t ResolvePending();

		/** 登録済みの対応をその場で引く(スクリプトの document の書き換え用。未登録は無効ハンドル)。 */
		[[nodiscard]] ZNENGINE_API EntityHandle FindEntity(uint64_t entityId) const override;
		[[nodiscard]] ZNENGINE_API ComponentHandle FindComponent(uint64_t entityId, uint64_t componentId) const override;

		[[nodiscard]] ZNENGINE_API uint64_t SaveEntityRef(const void* handle) override;
		ZNENGINE_API void LoadEntityRef(void* handle, uint64_t entityId) override;
		ZNENGINE_API void SaveComponentRef(const void* handle, uint64_t& outEntityId, uint64_t& outComponentId) override;
		ZNENGINE_API void LoadComponentRef(void* handle, uint64_t entityId, uint64_t componentId) override;

	private:
		struct PendingEntityRef final
		{
			EntityHandle* target{ nullptr };
			uint64_t entityId{ 0 };
		};
		struct PendingComponentRef final
		{
			ComponentHandle* target{ nullptr };
			uint64_t componentId{ 0 };
		};
		struct SavedComponentIds final
		{
			uint64_t entityId{ 0 };
			uint64_t componentId{ 0 };
		};

		std::unordered_map<uint64_t, EntityHandle> _entities{};          // entityId → ハンドル
		std::unordered_map<uint64_t, ComponentHandle> _components{};     // componentId → ハンドル
		std::unordered_map<uint64_t, uint64_t> _entityIds{};             // EntityHandle raw → entityId
		std::unordered_map<uint64_t, SavedComponentIds> _componentIds{}; // serial → { entityId, componentId }
		std::vector<PendingEntityRef> _pendingEntities{};
		std::vector<PendingComponentRef> _pendingComponents{};
	};
}
