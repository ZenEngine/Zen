#pragma once
#include "EntityComponent.h"
#include "EntityHandle.h"
#include <ZnEngine/EngineApi.h>
#include <ZnCore/AssertionMacros.h>       // move 構築 / 代入の所属検査(ZEN_CHECK。WorldTypeIndex.md D10)
#include <ZnCore/Containers/InplaceVector.h>
#include <ZnEngine/Entity/ComponentClass.h> // 部品の型(C++ / スクリプト)= CreateComponent の引数
#include <ZnCore/Reflection/Cast.h>       // FindComponentByType<T>(多相 Cast 検索)用
#include <ZnCore/Reflection/SubclassOf.h> // FindComponentByType(TSubclassOf) 用
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace zen
{
	class TypeInfo;     // ZnCore/Reflection/TypeInfo.h(= C++ の型情報。C# 側ミラーは ZnClass)
	class World;  // 階層(親子)の張り替えを管理する所有者

	/**
	* シーンの配置オブジェクト。コンポーネントの集合を<b>フラット</b>に所有する
	* (コンポーネント間の階層は持たない)。transform の親子は<b>エンティティ階層</b>(<see cref="GetChildren"/>)で表し、
	* 張り替えは <see cref="World"/> が管理する。World が Entity を所有(slot_map。ページ固定で erase まで動かない)。
	* move-only だが、World 所属の Entity は move の元にも先にもできない(World の型索引が追従しないので ZEN_CHECK で止める。
	* Docs/Design/WorldTypeIndex.md D10)。コンポーネントの出入りは AddComponent / DestroyComponent* / World::DestroyEntity* だけ。
	*/
	class ZNENGINE_API Entity
	{
	public:
		// unique_ptr のコンポーネントを所有するため move-only(暗黙 copy は InplaceVector のシグネチャに引きずられて
		// 「使うと ill-formed」になり誤検出を招くので明示 delete する)。
		Entity() = default;
		Entity(const Entity&) = delete;
		Entity& operator=(const Entity&) = delete;

		/**
		* move 構築。移動元は **World 未所属**(`_world == nullptr`)に限る(ZEN_CHECK。Docs/Design/WorldTypeIndex.md D10)。
		* World 所属の個体を移動元にすると、その _components は World の型索引(EntityComponent* を持つ)が追従しないまま
		* 別の器へ移り、索引が dangling になる。slot_map は in-place 構築で要素を move しないので、実運用では発火しない。
		* 検査はメンバの移動より前(最初のメンバ初期化子の中)で行う。= default にできないのはこのため。
		* **メンバを足したら、この move 構築と下の move 代入の両方に足す**(メンバ単位で書いているので漏れると移らない)。
		*/
		Entity(Entity&& other) noexcept
			: _name{ std::move(CheckMoveSource(other)._name) } // 宣言順で最初のメンバ = ここで検査が先に走る
			, _flags{ other._flags }
			, _parent{ other._parent }
			, _children{ std::move(other._children) }
			, _world{ other._world }
			, _id{ other._id }
			, _stableKind{ other._stableKind }
			, _stableValue{ other._stableValue }
			, _components{ std::move(other._components) }
		{
		}

		/**
		* move 代入。移動元・移動先の**両方が World 未所属**のときだけ許す(ZEN_CHECK。D10)。`*world.GetEntity(id) = Entity{}`
		* のような所属個体の上書きは、旧 _components が索引から外れずに破棄されるので弾く。検査はメンバの移動・破棄より前。
		*/
		Entity& operator=(Entity&& other) noexcept
		{
			ZEN_CHECK(_world == nullptr && other._world == nullptr);
			if (this != &other)
			{
				_name = std::move(other._name);
				_flags = other._flags;
				_parent = other._parent;
				_children = std::move(other._children);
				_world = other._world;
				_id = other._id;
				_stableKind = other._stableKind;
				_stableValue = other._stableValue;
				_components = std::move(other._components);
			}
			return *this;
		}

		// ----- 名前(GameObject 名相当)-----
		[[nodiscard]] const std::string& GetName() const noexcept { return _name; }
		void SetName(std::string name) { _name = std::move(name); }

		// 自分の安定 ID(World が CreateEntity 時に焼き込む。単体構築時は無効)。
		// カメラ解決や world transform 合成など、走査中に id が要るシステム用の読み取り口。
		[[nodiscard]] EntityHandle GetId() const noexcept { return _id; }

		// ----- 安定キー(Docs/Design/GameVerificationLoop.md §5.1)-----
		// 実行をまたいで同じ個体を指す観測用のキー。EntityHandle(保存禁止・セッション内でしか意味を持たない)とは別。
		//  - Level   : レベル由来。値 = エディタのセッション id(PIE / SceneSync)または cooked の local id(スタンドアロン)。
		//  - Spawned : 実行時生成。値 = World ごとの生成の通し番号(決定的な実行なら同じ番号が付く)。
		// 書き手は World(CreateEntity で Spawned を採番)と、レベルを流し込む側(SetStableKey で Level に差し替える)。
		enum class StableKeyKind : uint8_t
		{
			Spawned = 0,
			Level = 1,
		};
		[[nodiscard]] StableKeyKind GetStableKeyKind() const noexcept { return _stableKind; }
		[[nodiscard]] uint64_t GetStableKeyValue() const noexcept { return _stableValue; }

		// ----- 可視性(Docs/Design/EntityVisibility.md)-----
		// 2 つの入力と 1 つの導出値。**setter は World にだけある**(階層導出と変更通知が World の責務。SetParent と同じ規約):
		//  - Visible       : 永続(レベル/Prefab に保存・cook・C# から読み書き・Cutscene が書く)。既定 true
		//  - EditorHidden  : 一時(エディタ World のみ。保存/cook/Clone 対象外=PIE 世界へ複製しない)。既定 false
		//  - VisibleInHierarchy = Visible && !EditorHidden && parent.VisibleInHierarchy(World が再計算するキャッシュ)
		// 可視性 ≠ 物理/Tick(非表示でも衝突・スクリプトは動く)。描画側の消費は結線層の入口 1 か所
		// (RenderSceneBinder::SyncEntity)だけで、各 feature に判定コードは存在しない。
		[[nodiscard]] bool IsVisible() const noexcept { return (_flags & kFlagVisible) != 0; }
		[[nodiscard]] bool IsEditorHidden() const noexcept { return (_flags & kFlagEditorHidden) != 0; }
		[[nodiscard]] bool IsVisibleInHierarchy() const noexcept { return (_flags & kFlagVisibleInHierarchy) != 0; }
		/** 完成通知(World::NotifyEntityReady)を受けたか。結線層は Ready 前の追加・変更を無視し、Ready で丸ごと結線する(ComponentBinding.md D5)。 */
		[[nodiscard]] bool IsReady() const noexcept { return (_flags & kFlagReady) != 0; }

		// ----- エンティティ階層(transform 親子)。張り替えは World::SetParent / Reparent -----
		[[nodiscard]] EntityHandle GetParent() const noexcept { return _parent; }
		[[nodiscard]] const std::vector<EntityHandle>& GetChildren() const noexcept { return _children; }

		// ----- コンポーネント(フラット)-----
		/**
		* 部品を作って追加する(**作る入口はこれ 1 つ**。Docs/Design/EntityCreationAndValues.md)。値は作った後で
		* ReadComponentValues(ZnEngine/Entity/ComponentValues.h)。名前しか無ければ先に FindComponentClass で型を引く。
		*  - C++ の型: EntityComponent 派生かつ reflection 登録済みでデフォルト構築可能なこと。ZNCLASS(DisallowMultiple) の型が
		*    既に付いていれば作らない(同じ実型ならその個体を返し、違えば nullptr。どちらも Warning)。
		*  - スクリプト型: アンカー(ScriptComponent)を足す(managed のインスタンスは World の通知を受けた購読者が作る)。
		* 生成した(または DisallowMultiple でまとめた先の)部品を返す。所有は本エンティティ。失敗で nullptr。
		*/
		EntityComponent* CreateComponent(const ComponentClass& componentClass);

		/**
		* T(またはその派生)の最初のコンポーネントを reflection Cast で多相検索する(RTTI 非依存・無ければ nullptr)。
		* ライト/メッシュ収集で sibling の TransformComponent や、基底 LightComponent(派生 Point/Directional 含む)を
		* 拾うのに使う。型引数版なので戻り値も T*。
		*/
		template<typename T>
		[[nodiscard]] T* FindComponentByType()
		{
			// 最初の一致で止める(追加順 = World の型索引と同じ順。Docs/Design/WorldTypeIndex.md §4.5 の「Entity 単位の呼び手」が
			// 索引の要素ごとにこれを呼ぶので、全要素を回さない)。
			for (const std::unique_ptr<EntityComponent>& component : _components)
			{
				if (T* found{ Cast<T>(component.get()) })
				{
					return found;
				}
			}
			return nullptr;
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

		/**
		* このエンティティが所有するコンポーネントの破棄を**要求**する(未所有/失効ハンドルは no-op)。
		* World 所属なら**遅延**: 実行(通知・取り外し・解放)は World::FlushPendingDestroys の同期点で、
		* それまで対象は完全に生きている(Docs/Design/DeferredDestroy.md)。World 未所属(単体構築)は即時。
		*
		* **ポインタではなくハンドルで受ける**。コンポーネントは entity 単位ではなく単体でも破棄され、
		* 解放されたアドレスは次の AddComponent が再利用し得る。失効ポインタを渡すと
		* 「同じ entity の別コンポーネント」に一致して**別物を壊す**が、ハンドルは単調採番で
		* 再利用されないため一致せず no-op に落ちる(失敗の向きが安全側)。
		*/
		void DestroyComponent(ComponentHandle componentHandle);

		/**
		* コンポーネントを**その場で**破棄する(直前に OnComponentRemoving を通知)。
		* オーケストレーション層専用(エディタ同期の Detach 等、外して同フレームで付け直す順序に依存する処理)。
		* 反復中・観測者コールバック中・ゲームプレイコードからは呼ばない。
		*/
		void DestroyComponentImmediate(ComponentHandle componentHandle);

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

		/** move 構築の移動元の所属検査(D10)。メンバ初期化子から呼ぶので、メンバの移動より前に走る。 */
		[[nodiscard]] static Entity& CheckMoveSource(Entity& other) noexcept
		{
			ZEN_CHECK(other._world == nullptr);
			return other;
		}

		static constexpr uint8_t kFlagVisible{ 1u << 0 };
		static constexpr uint8_t kFlagEditorHidden{ 1u << 1 };
		static constexpr uint8_t kFlagVisibleInHierarchy{ 1u << 2 };
		static constexpr uint8_t kFlagReady{ 1u << 3 }; // NotifyEntityReady 済み(World が立てる。複製・保存の対象外)

		std::string _name;
		uint8_t _flags{ kFlagVisible | kFlagVisibleInHierarchy }; // 可視性(World が更新)。既定 = 表示
		EntityHandle _parent{};                  // 既定(raw 0)= ルート(親なし)
		std::vector<EntityHandle> _children{};
		World* _world{ nullptr };            // 所属 World(CreateEntity で焼き込み。単体構築は null=通知なし)
		EntityHandle _id{};                      // 自分の安定 ID(component 追加/削除の通知に使う)
		StableKeyKind _stableKind{ StableKeyKind::Spawned }; // 安定キー(World が採番 / レベル読み込みが差し替え)
		uint64_t _stableValue{ 0 };

		// 所有(フラット)。容量引数 4 は Transform + Mesh + Collider(+ RigidBody)までヒープ無しの意図(Collision.md D8)だが、
		// 現状の InplaceVector は std::vector の別名なので inline 格納は効いていない(要素の順は追加順で、World の型索引と同じ)。
		InplaceVector<std::unique_ptr<EntityComponent>, 4> _components{};
	};
}
