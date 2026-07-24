#pragma once
#include "EntityComponent.h"
#include "EntityId.h"
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Containers/InplaceVector.h>
#include <ZnCore/Reflection/Cast.h>       // FindComponentByType<T>(多相 Cast 検索)用
#include <ZnCore/Reflection/SubclassOf.h> // FindComponentByType(TSubclassOf) 用
#include <memory>
#include <string>
#include <vector>

namespace zen
{
	class TypeInfo;     // ZnCore/Reflection/TypeInfo.h(= C++ の型情報。C# 側ミラーは ZnClass)
	class World;  // 階層(親子)の張り替えを管理する所有者

	/**
	* シーンの配置オブジェクト(Unity の GameObject 相当)。コンポーネントの集合を<b>フラット</b>に所有する
	* (コンポーネント間の階層は持たない)。transform の親子は<b>エンティティ階層</b>(<see cref="GetChildren"/>)で表し、
	* 張り替えは <see cref="World"/> が管理する。World が Entity を所有(slot_map)。move-only。
	*/
	class ZNENGINE_API Entity
	{
	public:
		// unique_ptr のコンポーネントを所有するため move-only(暗黙 copy は InplaceVector のシグネチャに引きずられて
		// 「使うと ill-formed」になり誤検出を招くので明示 delete する)。
		Entity() = default;
		Entity(Entity&&) noexcept = default;
		Entity& operator=(Entity&&) noexcept = default;
		Entity(const Entity&) = delete;
		Entity& operator=(const Entity&) = delete;

		// ----- 名前(GameObject 名相当)-----
		[[nodiscard]] const std::string& GetName() const noexcept { return _name; }
		void SetName(std::string name) { _name = std::move(name); }

		// 自分の安定 ID(World が CreateEntity 時に焼き込む。単体構築時は無効)。
		// カメラ解決や world transform 合成など、走査中に id が要るシステム用の読み取り口。
		[[nodiscard]] EntityId GetId() const noexcept { return _id; }

		// ----- エンティティ階層(transform 親子)。張り替えは World::SetParent / Reparent -----
		[[nodiscard]] EntityId GetParent() const noexcept { return _parent; }
		[[nodiscard]] const std::vector<EntityId>& GetChildren() const noexcept { return _children; }

		// ----- コンポーネント(フラット)-----
		/**
		* 型からコンポーネントを生成して追加する(フラット)。
		* `componentType` は EntityComponent 派生かつ reflection 登録(ZEN_REFLECT)済みでデフォルト構築可能なこと。
		* 生成したコンポーネントを返す(呼び出し側がフィールドを書ける。所有は本エンティティ)。失敗で nullptr。
		*/
		EntityComponent* CreateComponent(const TypeInfo* componentType);

		/**
		* T(またはその派生)の最初のコンポーネントを reflection Cast で多相検索する(RTTI 非依存・無ければ nullptr)。
		* ライト/メッシュ収集で sibling の TransformComponent や、基底 LightComponent(派生 Point/Directional 含む)を
		* 拾うのに使う。型引数版なので戻り値も T*。
		*/
		template<typename T>
		[[nodiscard]] T* FindComponentByType()
		{
			T* found{ nullptr };
			ForEachComponent([&found](EntityComponent& component)
			{
				if (found == nullptr) { found = Cast<T>(&component); }
			});
			return found;
		}

		/**
		* componentClass の<b>実型に厳密一致</b>する最初のコンポーネントを返す(無ければ nullptr)。型を値で受ける版。
		* SceneSync の AttachComponent(upsert=既存があれば生成せず上書き)/ DetachComponent で使う。
		* const TypeInfo* からは TSubclassOf の暗黙変換でそのまま渡せる。
		*/
		[[nodiscard]] EntityComponent* FindComponentByType(TSubclassOf<EntityComponent> componentClass);

		/**
		* 既存コンポーネントを追加し所有を引き取る(フラット)。component は new 済みであること。
		* 型(基底含む)が ZNCLASS(RequireComponent = X) を宣言していれば、不足分の X を**先に**
		* 自動追加する(再帰。全追加経路——reflection/CreateComponent/直接 new——の単一合流点)。
		*/
		void AddComponent(EntityComponent* component);

		/** このエンティティのコンポーネントを破棄する。 */
		void DestroyComponent(ComponentID componentID);

		/** 所有する各コンポーネントへ fn(EntityComponent&) を適用する(ライト収集などの走査用)。 */
		template<typename F>
		void ForEachComponent(F&& fn) const
		{
			for (const std::unique_ptr<EntityComponent>& component : _components)
			{
				fn(*component);
			}
		}

	private:
		friend class World; // _name/_parent/_children/_world/_id は World(階層と所属の真実)が更新する

		std::string _name;
		EntityId _parent{};                  // 既定(raw 0)= ルート(親なし)
		std::vector<EntityId> _children{};
		World* _world{ nullptr };            // 所属 World(CreateEntity で焼き込み。単体構築は null=通知なし)
		EntityId _id{};                      // 自分の安定 ID(component 追加/削除の通知に使う)

		InplaceVector<std::unique_ptr<EntityComponent>, 2> _components{}; // 所有(フラット)
	};
}
