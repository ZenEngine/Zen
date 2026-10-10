#include <ZnEngine/Entity/PrefabInstantiator.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityAssembly.h> // 組み立ての単一入口(SceneSync と共通)
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPrefab, Info, All);

		// cooked Prefab のヘッダ(cook host と一致させる)。'ZPFB'。
		constexpr uint32_t kCookedMagic{ 0x5A504642u };
		// v3: スクリプトコンポーネント record(型名 + ZTFS v2 blob)
		// v4: コンポーネント record に componentLocalId:u64(型名の直後)= 参照プロパティ(ComponentHandle)の解決キー
		constexpr uint32_t kCookedVersion{ 4 }; // PrefabCookHost と一致させる

		/** cooked から読んだスクリプト 1 個(アンカー追加と managed への通知はエンティティの native 部が揃ってから)。 */
		struct PendingScript final
		{
			String type{};                // managed 型の完全名(例 "Game.ThirdPersonCharacterScript")
			std::vector<uint8_t> fields{}; // ZTFS v2 blob(空可 = 既定値)。中身は managed が復号する
			EntityHandle owner{};          // 取り付け先(全個体の生成後にまとめて取り付けるので控える)
			uint64_t componentLocalId{ 0 }; // cooked のコンポーネント id(スクリプト個体への参照の解決キー)
			ComponentHandle anchor{};      // 作ったアンカー(= スクリプト個体)
		};
	}

	namespace
	{
		/** cooked エンティティ列の実体化本体。rootTransform が null なら cooked のトランスフォームのまま(レベル)。 */
		PrefabSpawnResult SpawnCookedEntities(
			World& world,
			ResourceManager& resources,
			const Span<const std::byte> cooked,
			const EntityHandle parent,
			const WorldTransform* rootTransform,
			bool levelStableKeys);
	}

	PrefabSpawnResult SpawnPrefab(
		World& world,
		ResourceManager& resources,
		const ResPrefab& prefab,
		const EntityHandle parent,
		const WorldTransform& transform)
	{
		return SpawnCookedEntities(world, resources, prefab.CookedEntities(), parent, &transform, false);
	}

	PrefabSpawnResult SpawnLevel(World& world, ResourceManager& resources, const ResPrefab& level)
	{
		// レベル由来の個体は cooked の local id を安定キーにする(GameVerificationLoop.md §5.1。Prefab の実行時生成は通し番号のまま)。
		return SpawnCookedEntities(world, resources, level.CookedEntities(), EntityHandle{}, nullptr, true);
	}

	PrefabSpawnResult SpawnLevelChunk(World& world, ResourceManager& resources, const Span<const std::byte> cookedEntities)
	{
		return SpawnCookedEntities(world, resources, cookedEntities, EntityHandle{}, nullptr, true);
	}

	namespace
	{
	PrefabSpawnResult SpawnCookedEntities(
		World& world,
		ResourceManager& resources,
		const Span<const std::byte> cooked,
		const EntityHandle parent,
		const WorldTransform* rootTransform,
		const bool levelStableKeys)
	{
		PrefabSpawnResult result{};

		BinaryReader reader{ std::vector<std::byte>{ cooked.begin(), cooked.end() }, 0, kCookedVersion };

		uint32_t magic{ 0 };
		uint32_t version{ 0 };
		reader(magic, version);
		if (reader.HasError() || magic != kCookedMagic || version != kCookedVersion)
		{
			ZEN_LOG(LogPrefab, Error, u8"cooked Prefab ではありません(マジック/バージョン不一致)。");
			return result;
		}

		// 依存アセット(mesh/material 等)の Guid 一覧。Guid→パスの登録は供給側の責務
		// (エディタ経路では cook-on-resolve が RegisterAssetPath を先に送っている)ので、
		// ここでは読み飛ばす。将来プリロード(ResourceManager::RequestLoad)を挟むならこの一覧を使う。
		uint32_t dependencyCount{ 0 };
		reader(dependencyCount);
		for (uint32_t i{ 0 }; i < dependencyCount && !reader.HasError(); ++i)
		{
			Guid dependency{};
			reader(dependency.low, dependency.high);
		}
		if (reader.HasError())
		{
			ZEN_LOG(LogPrefab, Error, u8"cooked Prefab が壊れています(依存リスト)。");
			return result;
		}
		(void)resources; // 依存の解決は供給側。実体化はリソースを引かない(参照は Guid のまま入る)

		uint32_t entityCount{ 0 };
		reader(entityCount);

		// スクリプトは**全個体(と native コンポーネント)を生成し終えてから**取り付ける。スクリプトの値の中の
		// オブジェクト参照は、取り付ける時点で相手が居ないとハンドルへ直せない(参照先が後ろに並ぶことがある)。
		std::vector<PendingScript> scripts{};

		// payload の id は **prefab-local**。spawn ごとの使い捨てマップで native EntityHandle へ写す。
		std::unordered_map<uint64_t, EntityHandle> localToNative{};
		localToNative.reserve(entityCount);
		// 参照プロパティ(EntityHandle / ComponentHandle)の cooked local id → ハンドル。参照先が後ろに並ぶことが
		// あるので、全エンティティを生成し終えてから引き直す。
		ObjectRefResolver refs{};

		for (uint32_t i{ 0 }; i < entityCount; ++i)
		{
			uint64_t localId{ 0 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{};
			uint8_t visible{ 1 };
			reader(localId, parentLocalId, index, name, visible);
			if (reader.HasError())
			{
				ZEN_LOG(LogPrefab, Error, u8"cooked Prefab が壊れています(エンティティ {Index})。", i);
				return result;
			}

			// 親: prefab 内の親(先に生成済み = cook が親→子の順で並べている)。ルートは呼び出し側の parent。
			EntityHandle nativeParent{ parent };
			if (parentLocalId != 0)
			{
				const auto it{ localToNative.find(parentLocalId) };
				if (it != localToNative.end())
				{
					nativeParent = it->second;
				}
			}

			const EntityHandle id{ world.CreateEntity(std::string{ reinterpret_cast<const char*>(name.GetData()), name.Len() }) };
			(void)world.SetParent(id, nativeParent, index);
			world.SetVisible(id, visible != 0); // 永続の可視フラグ(EditorHidden は cooked に存在しない)
			if (levelStableKeys)
			{
				world.SetStableKey(id, Entity::StableKeyKind::Level, localId);
			}
			localToNative.emplace(localId, id);
			refs.RegisterEntity(localId, id);
			result.entities.push_back(id);

			Entity* entity{ world.GetEntity(id) };
			if (entity == nullptr)
			{
				return result; // ありえないが、壊れた World には触らない
			}

			uint32_t componentCount{ 0 };
			reader(componentCount);
			for (uint32_t c{ 0 }; c < componentCount && !reader.HasError(); ++c)
			{
				String typeName{};
				uint64_t componentLocalId{ 0 };
				reader(typeName, componentLocalId);

				if (typeName.ToView() == StringView{ ScriptComponent::StaticTypeInfo().GetName() })
				{
					// スクリプト record: 型名 + blob。native の実体は組まず、後段でアンカー追加+managed 通知。
					PendingScript& script{ scripts.emplace_back() };
					reader(script.type, script.fields);
					script.owner = id;
					script.componentLocalId = componentLocalId;
					continue;
				}

				const TypeInfo* type{ TypeRegistry::Get().FindByName(typeName.ToView()) };
				if (type == nullptr)
				{
					ZEN_LOG(LogPrefab, Warning,
						u8"未知のコンポーネント型です(skip): {Type}", typeName.GetData());
					// タグ付きブロブは自己記述なので、読み捨てるには型が要る。型が無い = これ以上読めない。
					ZEN_LOG(LogPrefab, Error, u8"cooked Prefab を読み進められません(未知型)。");
					return result;
				}

				// record 1 個 = 個体 1 個(同じ型が既に付いていても足す。型で upsert すると同型の 2 個目が 1 個目へ潰れる)。
				EntityComponent* component{ CreateNativeComponent(*entity, *type) };
				if (component == nullptr || !LoadTagged(reader, component, *type, &refs))
				{
					ZEN_LOG(LogPrefab, Error, u8"コンポーネントの読み込みに失敗しました: {Type}", typeName.GetData());
					return result;
				}
				refs.RegisterComponent(componentLocalId, component->GetComponentHandle());
			}

			if (reader.HasError())
			{
				ZEN_LOG(LogPrefab, Error, u8"cooked Prefab が壊れています(コンポーネント)。");
				return result;
			}
		}

		if (result.entities.empty())
		{
			return result;
		}
		result.root = result.entities.front();

		// スクリプト: native 部が揃ってから結線する(アンカーと値は EntityAssembly = SceneSync と同じ入口。値はアンカーが運び、
		// World の通知で managed へ届く。購読者の居ない運転ではアンカーと値だけ残る)。
		//
		// 生成の順序(個体を全部作る → 対応表へ登録 → 値を入れて参照を引く → 公開):
		//  ① 全スクリプトのアンカーを先に作って対応表へ登録する(managed はここで既定値のインスタンスを作る)。
		//  ② 参照を引く(native の ResolvePending)。スクリプトへの参照もアンカーのハンドルで引ける。
		//  ③ スクリプトの値を渡す。値の中のオブジェクト参照(cooked local id)は、managed へ渡す前に実行時ハンドルへ書き換える。
		//     全スクリプトのインスタンスが①で出来ているので、並び順に関係なくスクリプト → スクリプトの参照が入る。
		//  ④ 完成を通知し、最後にスクリプトのライフサイクルを呼ぶ(attach バッチの終了)。
		world.BeginAttachBatch(); // スクリプトの購読者(どの World でも同じ)がライフサイクルを ④ まで止める
		for (PendingScript& script : scripts)
		{
			if (Entity* owner{ world.GetEntity(script.owner) })
			{
				if (const ScriptComponent* anchor{ CreateScriptAnchor(*owner, script.type.ToView()) })
				{
					script.anchor = anchor->GetComponentHandle();
					refs.RegisterComponent(script.componentLocalId, script.anchor);
				}
			}
		}

		if (const uint32_t unresolved{ refs.ResolvePending() }; unresolved != 0)
		{
			ZEN_LOG(LogPrefab, Warning, u8"解決できない参照プロパティが {Count} 件あります(参照先が cooked に含まれていません)。", unresolved);
		}

		for (PendingScript& script : scripts)
		{
			Entity* owner{ world.GetEntity(script.owner) };
			if (owner == nullptr || !script.anchor.IsValid())
			{
				continue;
			}
			// blob は C++ から見て不透明(復号は managed)。ZTFS として読めない blob は**そのまま渡す**(何も書き換えない)。
			// 書き換えるのは wire ObjectRef の 16B だけで、長さも他の値も変わらない。
			const Span<std::byte> fields{ reinterpret_cast<std::byte*>(script.fields.data()), script.fields.size() };
			(void)TranslateObjectRefsInDocument(fields, refs);
			(void)AttachScriptComponent(world, script.owner, *owner, script.type.ToView(),
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(script.fields.data()), script.fields.size() },
				script.anchor);
		}

		// ルートのワールド TRS を適用する(親がある場合はローカルとして扱う ── 呼び出し側の意図に合わせて
		// 「ここに置く」を素直に実現する。親付き spawn で厳密な世界座標が要るなら呼び出し側で逆合成する)。
		// レベル(rootTransform == nullptr)は cooked の値のまま。
		if (rootTransform != nullptr)
		{
			if (Entity* root{ world.GetEntity(result.root) })
			{
				if (TransformComponent* transformComponent{ root->FindComponentByType<TransformComponent>() })
				{
					transformComponent->SetLocalTransform(rootTransform->translation, rootTransform->rotation, rootTransform->scale);
				}
			}
		}

		// **完成**を通知する(component が全て付き、値も入った後)。描画 binding はこれで追従する
		// = Engine は Renderer を知らないままでよい。
		for (const EntityHandle id : result.entities)
		{
			world.NotifyEntityReady(id);
		}
		// 最後にスクリプトのライフサイクル(全個体が揃い、値も参照も入り、native の結線も済んだ状態で初期化コードが走る)。
		world.EndAttachBatch();
		return result;
	}
	}
}
