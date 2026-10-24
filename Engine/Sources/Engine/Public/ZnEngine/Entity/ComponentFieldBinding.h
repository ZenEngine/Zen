#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/ComponentFieldAccess.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class World;
	class EntityComponent;

	/** 書き込み先の宣言(cook 産物の write manifest と同形: エンティティ × コンポーネント型 × フィールド)。 */
	struct ComponentFieldTarget final
	{
		EntityHandle entity{};
		uint32_t componentTypeId{ 0 };
		uint32_t fieldId{ 0 };
	};

	/**
	* 「解決は 1 回、毎フレームは直書き」のためのフィールド束縛表。
	*
	* <see cref="WriteComponentField"/> は呼ぶたびにエンティティ → 型 → コンポーネント → フィールドを探索する。
	* 再生中に毎フレーム同じ場所へ書く用途(シーケンサー・アニメーション)では、Play 時に束縛して
	* { component*, offset, size, setterFn } を持ち、Commit は「setter があれば直の関数呼び出し、
	* 無ければ memcpy」+ MarkChanged だけにする(§2-5 Gather/Commit)。
	*
	* ポインタの寿命は WorldObserver で守る: エンティティ破棄 / コンポーネント除去で該当エントリを無効化し、
	* コンポーネント追加でそのエンティティのエントリを未解決へ戻す(次の Write で再解決 = 破棄→再生成にも追従)。
	* エントリの添字は束縛表の生存中安定(呼び出し側が並び順で持てる)。
	*
	* Transform は 3 フィールド別々に書くと MarkChanged が 3 回になるので、<see cref="BindTransform"/> +
	* <see cref="WriteTransform"/> で TRS をまとめて 1 回で書く。
	*/
	class ZNENGINE_API ComponentFieldBindings final : public WorldObserver
	{
	public:
		explicit ComponentFieldBindings(World& world);
		~ComponentFieldBindings() override;

		ComponentFieldBindings(const ComponentFieldBindings&) = delete;
		ComponentFieldBindings& operator=(const ComponentFieldBindings&) = delete;

		/** フィールドを束縛し、添字を返す(解決は遅延 = 最初の Read/Write)。 */
		uint32_t Bind(const ComponentFieldTarget& target);

		/** TransformComponent の TRS をまとめて束縛する。 */
		uint32_t BindTransform(EntityHandle entity);

		/** 解決済みで、書き込み先が生きているか(未解決なら解決を試みる)。 */
		[[nodiscard]] bool IsBound(uint32_t index);

		/** 束縛したフィールドへ生バイトを書く(size は転送サイズと一致必須)。失敗 = 解決不能 / サイズ不一致。 */
		bool Write(uint32_t index, const void* value, uint32_t size);

		bool Read(uint32_t index, void* outValue, uint32_t size);

		/** BindTransform したエントリへ TRS を 1 回の MarkChanged で書く。 */
		bool WriteTransform(uint32_t index, const Vector3f& translation, const Quaternion& rotation, const Vector3f& scale);

		bool ReadTransform(uint32_t index, Vector3f& outTranslation, Quaternion& outRotation, Vector3f& outScale);

		[[nodiscard]] size_t Count() const noexcept { return _entries.size(); }
		[[nodiscard]] const ComponentFieldTarget& TargetOf(uint32_t index) const { return _entries[index].target; }

		/** 全エントリを未解決へ戻す(明示上書きの差し替え後など)。 */
		void InvalidateAll() noexcept;

		void Clear() noexcept;

		// ---- WorldObserver ----
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;
		void OnComponentAdded(EntityHandle id, Entity& entity, EntityComponent& component) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;

	private:
		struct Entry final
		{
			ComponentFieldTarget target{};
			EntityComponent* component{ nullptr };
			uint32_t offset{ 0 };
			uint32_t size{ 0 };
			uint8_t bitMask{ 0 }; // Bool のビットフィールド(0 = 通常)。ComponentFieldAccess.h 参照
			/** 解決時にキャッシュした「正しい書き込み口」(nullptr = 直書き)。ComponentFieldAccess.h 参照。 */
			void (*setterFn)(void* object, const void* value){ nullptr };
			bool isTransform{ false };
			bool resolved{ false };
			/** 解決を試みて失敗した(存在しない)。次の構造変更まで再試行しない = 毎フレームの探索コストを避ける。 */
			bool missing{ false };
		};

		bool Resolve(Entry& entry);
		[[nodiscard]] Entry* Ready(uint32_t index);

		World& _world;
		std::vector<Entry> _entries{};
	};
}
