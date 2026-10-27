#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/ComponentValues.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

#include <cstring>
#include <unordered_set>
#include <vector>

// 参照プロパティ(Docs/Design/EntityReference.md §2):
//   ZNPROPERTY() EntityHandle / ComponentHandle / TComponentHandle<T>
// - cooked の spawn で cooked local id からハンドルへ解決される(参照先が後ろに並んでいても)
// - reflection の分類(EntityRef / ComponentRef + 型制約)
// - ハンドルの同一性(serial だけ)と解決(owner を引いて serial で走査 + Cast<T>)
// - シリアライズの境界でだけ id になる(変換器なしでは生のハンドル値を運ばない)
// - World の複製(PIE)で複製先のハンドルへ引き直される(参照先が後から複製される順序でも)
using namespace zen;

namespace
{
	/** 参照先になる probe。 */
	class RefTargetComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		int32_t _tag{ 0 };
	};

	ZEN_BEGIN_REFLECT_CLASS(RefTargetComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_tag)
	ZEN_END_REFLECT(RefTargetComponent)

	/** 3 種類の参照プロパティ + 配列を持つ probe。ZNCLASS は付けない(手書き reflection。生成コードと同じ形)。 */
	class RefHolderComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		EntityHandle _anchor{};
		ComponentHandle _any{};
		TComponentHandle<RefTargetComponent> _target{};
		std::vector<EntityHandle> _anchors{};
	};

	ZEN_BEGIN_REFLECT_CLASS(RefHolderComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_anchor)
		ZEN_REFLECT_FIELD(_any)
		ZEN_REFLECT_FIELD(_target)
		ZEN_REFLECT_FIELD(_anchors)
	ZEN_END_REFLECT(RefHolderComponent)

	/** 自分と同じ型のコンポーネントを指す(連結リスト / 親子関係など)。型制約が登録中の型自身になる。 */
	class SelfRefComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		TComponentHandle<SelfRefComponent> _next{};
	};

	ZEN_BEGIN_REFLECT_CLASS(SelfRefComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_next)
	ZEN_END_REFLECT(SelfRefComponent)

	/** 互いを指し合う 2 つの型(相互参照)。片方の登録の途中で、もう片方の登録が始まる形。 */
	class MutualBComponent;
	class MutualAComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		TComponentHandle<MutualBComponent> _partner{};
	};
	class MutualBComponent final : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		TComponentHandle<MutualAComponent> _partner{};
	};

	ZEN_BEGIN_REFLECT_CLASS(MutualAComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_partner)
	ZEN_END_REFLECT(MutualAComponent)

	ZEN_BEGIN_REFLECT_CLASS(MutualBComponent)
		ZEN_REFLECT_SUPER(EntityComponent)
		ZEN_REFLECT_FIELD(_partner)
	ZEN_END_REFLECT(MutualBComponent)

	[[nodiscard]] const ReflectedField* FindField(const TypeInfo& type, const char8_t* name)
	{
		return type.FindFieldInHierarchy(HashReflectedName(name));
	}

	[[nodiscard]] BinaryReader MakeReader(const BinaryWriter& writer)
	{
		const Span<const std::byte> bytes{ writer.GetData() };
		return BinaryReader{ std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
	}
}

TEST(ObjectRefPropertyTest, ReflectionClassifiesHandleProperties)
{
	const TypeInfo& type{ RefHolderComponent::StaticTypeInfo() };

	const ReflectedField* anchor{ FindField(type, u8"_anchor") };
	ASSERT_NE(anchor, nullptr);
	EXPECT_EQ(anchor->type.kind, ReflectedKind::EntityRef);

	const ReflectedField* any{ FindField(type, u8"_any") };
	ASSERT_NE(any, nullptr);
	EXPECT_EQ(any->type.kind, ReflectedKind::ComponentRef);
	EXPECT_EQ(any->type.GetComponentRefType(), nullptr); // 型なし = 型制約なし

	const ReflectedField* target{ FindField(type, u8"_target") };
	ASSERT_NE(target, nullptr);
	EXPECT_EQ(target->type.kind, ReflectedKind::ComponentRef);
	EXPECT_EQ(target->type.GetComponentRefType(), &RefTargetComponent::StaticTypeInfo()); // 型制約 = T

	const ReflectedField* anchors{ FindField(type, u8"_anchors") };
	ASSERT_NE(anchors, nullptr);
	EXPECT_EQ(anchors->type.kind, ReflectedKind::Vector);
	EXPECT_EQ(anchors->element.kind, ReflectedKind::EntityRef);

	// 生バイトで転送してはならない(既定の memcpy 経路に落ちたら値を落とす側へ倒す)。
	EXPECT_EQ(GetReflectedKindSize(ReflectedKind::EntityRef), 0u);
	EXPECT_EQ(GetReflectedKindSize(ReflectedKind::ComponentRef), 0u);
}

TEST(ObjectRefPropertyTest, HandleIdentityIsSerialOnlyAndResolves)
{
	World world{};
	const EntityHandle id{ world.CreateEntity("e") };
	auto* target{ new RefTargetComponent() };
	world.GetEntity(id)->AddComponent(target);

	const ComponentHandle handle{ target->GetComponentHandle() };
	EXPECT_TRUE(handle.IsValid());
	EXPECT_EQ(handle.owner, id);
	EXPECT_EQ(handle.Resolve(world), target);

	// 同一性は serial だけ: owner を知らないハンドルとも一致する(binder の表引き / World 外での組み立て)。
	const ComponentHandle serialOnly{ handle.serial };
	EXPECT_EQ(serialOnly, handle);
	EXPECT_EQ(std::hash<ComponentHandle>{}(serialOnly), std::hash<ComponentHandle>{}(handle));
	EXPECT_EQ(serialOnly.Resolve(world), nullptr); // owner が無ければ引けない
	const std::unordered_set<ComponentHandle> set{ handle };
	EXPECT_TRUE(set.contains(serialOnly));

	// 型つき: 合えば T*、合わなければ nullptr。型つき → 型なしは暗黙、逆は明示。
	const TComponentHandle<RefTargetComponent> typed{ handle };
	EXPECT_EQ(typed.Resolve(world), target);
	const TComponentHandle<TransformComponent> wrongType{ handle };
	EXPECT_EQ(wrongType.Resolve(world), nullptr);
	const ComponentHandle untyped{ typed };
	EXPECT_EQ(untyped, handle);
	const TComponentHandle<EntityComponent> asBase{ typed }; // Derived → Base は暗黙
	EXPECT_EQ(asBase.Resolve(world), target);

	// 破棄後は解決できない(世代照合 + serial は再利用されない)。
	world.DestroyEntityImmediate(id);
	EXPECT_EQ(handle.Resolve(world), nullptr);
	EXPECT_EQ(ComponentHandle{}.Resolve(world), nullptr);
}

TEST(ObjectRefPropertyTest, SerializationNeverCarriesRawHandles)
{
	World world{};
	const EntityHandle a{ world.CreateEntity("a") };
	const EntityHandle b{ world.CreateEntity("b") };
	auto* target{ new RefTargetComponent() };
	world.GetEntity(b)->AddComponent(target);
	auto* holder{ new RefHolderComponent() };
	world.GetEntity(a)->AddComponent(holder);
	holder->_anchor = b;
	holder->_any = target->GetComponentHandle();
	holder->_target = TComponentHandle<RefTargetComponent>{ target->GetComponentHandle() };
	holder->_anchors = { a, b };

	// 変換器なしで書く → id 0。変換器なしで読む → ハンドルに触らない。
	BinaryWriter writer{};
	SaveTagged(writer, holder, RefHolderComponent::StaticTypeInfo());

	RefHolderComponent untouched{};
	untouched._anchor = a; // 既存値(触られないことの確認用)
	{
		BinaryReader reader{ MakeReader(writer) };
		ASSERT_TRUE(LoadTagged(reader, &untouched, RefHolderComponent::StaticTypeInfo()));
	}
	EXPECT_EQ(untouched._anchor, a);
	EXPECT_FALSE(untouched._any.IsValid());
	ASSERT_EQ(untouched._anchors.size(), 2u); // 配列の長さは復元されるが、要素は無効のまま
	EXPECT_EQ(untouched._anchors[0], EntityHandle{});

	// 変換器ありで読むと、id 0(= 変換器なしで書かれた値)は「参照なし」として無効化される。
	RefHolderComponent cleared{};
	cleared._anchor = a;
	{
		ObjectRefResolver refs{};
		BinaryReader reader{ MakeReader(writer) };
		ASSERT_TRUE(LoadTagged(reader, &cleared, RefHolderComponent::StaticTypeInfo(), &refs));
		EXPECT_EQ(refs.ResolvePending(), 0u);
	}
	EXPECT_EQ(cleared._anchor, EntityHandle{});
}

TEST(ObjectRefPropertyTest, ResolverRoundTripsThroughIds)
{
	World world{};
	const EntityHandle a{ world.CreateEntity("a") };
	const EntityHandle b{ world.CreateEntity("b") };
	auto* target{ new RefTargetComponent() };
	world.GetEntity(b)->AddComponent(target);
	auto* holder{ new RefHolderComponent() };
	world.GetEntity(a)->AddComponent(holder);
	holder->_anchor = b;
	holder->_target = TComponentHandle<RefTargetComponent>{ target->GetComponentHandle() };
	holder->_anchors = { b, EntityHandle{}, a };

	// 書き出し: 登録した対応でハンドル → id。
	ObjectRefResolver writerRefs{};
	writerRefs.RegisterEntity(10, a);
	writerRefs.RegisterEntity(20, b);
	writerRefs.RegisterComponent(7, target->GetComponentHandle());
	BinaryWriter writer{};
	SaveTagged(writer, holder, RefHolderComponent::StaticTypeInfo(), &writerRefs);

	// 読み込み: 参照先を**後から**登録しても解決できる(読んだ時点では控えるだけ)。
	RefHolderComponent loaded{};
	ObjectRefResolver readerRefs{};
	BinaryReader reader{ MakeReader(writer) };
	ASSERT_TRUE(LoadTagged(reader, &loaded, RefHolderComponent::StaticTypeInfo(), &readerRefs));
	EXPECT_EQ(loaded._anchor, EntityHandle{}); // まだ未解決
	readerRefs.RegisterEntity(20, b);
	readerRefs.RegisterComponent(7, target->GetComponentHandle());
	// id 10(a)は登録しない = 解決できない参照が 1 件。
	EXPECT_EQ(readerRefs.ResolvePending(), 1u);

	EXPECT_EQ(loaded._anchor, b);
	EXPECT_EQ(loaded._target.Resolve(world), target);
	ASSERT_EQ(loaded._anchors.size(), 3u);
	EXPECT_EQ(loaded._anchors[0], b);
	EXPECT_EQ(loaded._anchors[1], EntityHandle{}); // 元から参照なし
	EXPECT_EQ(loaded._anchors[2], EntityHandle{}); // 未登録 = 無効のまま
}

TEST(ObjectRefPropertyTest, CloneWorldRemapsReferencesIncludingForwardOnes)
{
	World src{};
	// 参照元を先に、参照先を後に作る = 複製順でも参照先が後から現れる。
	const EntityHandle holderEntity{ src.CreateEntity("holder") };
	const EntityHandle targetEntity{ src.CreateEntity("target") };
	const EntityHandle doomed{ src.CreateEntity("doomed") };
	auto* target{ new RefTargetComponent() };
	target->_tag = 42;
	src.GetEntity(targetEntity)->AddComponent(target);
	auto* holder{ new RefHolderComponent() };
	src.GetEntity(holderEntity)->AddComponent(holder);
	holder->_anchor = targetEntity;
	holder->_any = target->GetComponentHandle();
	holder->_target = TComponentHandle<RefTargetComponent>{ target->GetComponentHandle() };
	holder->_anchors = { holderEntity, doomed };
	src.DestroyEntityImmediate(doomed); // 複製元で既に失効している参照

	World dst{};
	const std::vector<EntityHandleRemap> remap{ CloneWorld(src, dst) };
	ASSERT_EQ(remap.size(), 2u);

	EntityHandle dstHolderEntity{};
	EntityHandle dstTargetEntity{};
	for (const EntityHandleRemap& pair : remap)
	{
		if (pair.src == holderEntity) { dstHolderEntity = pair.dst; }
		if (pair.src == targetEntity) { dstTargetEntity = pair.dst; }
	}
	RefHolderComponent* dstHolder{ dst.GetEntity(dstHolderEntity)->FindComponentByType<RefHolderComponent>() };
	RefTargetComponent* dstTarget{ dst.GetEntity(dstTargetEntity)->FindComponentByType<RefTargetComponent>() };
	ASSERT_NE(dstHolder, nullptr);
	ASSERT_NE(dstTarget, nullptr);

	// 複製先のハンドルへ引き直されている(複製元のハンドル値のままではない)。
	EXPECT_EQ(dstHolder->_anchor, dstTargetEntity);
	EXPECT_EQ(dstHolder->_any.Resolve(dst), dstTarget);
	EXPECT_EQ(dstHolder->_target.Resolve(dst), dstTarget);
	EXPECT_NE(dstHolder->_target.serial, target->GetComponentHandle().serial);
	ASSERT_NE(dstHolder->_target.Resolve(dst), nullptr);
	EXPECT_EQ(dstHolder->_target.Resolve(dst)->_tag, 42);
	ASSERT_EQ(dstHolder->_anchors.size(), 2u);
	EXPECT_EQ(dstHolder->_anchors[0], dstHolderEntity); // 自己参照
	EXPECT_EQ(dstHolder->_anchors[1], EntityHandle{});  // 失効していた参照は無効のまま

	// 複製元は不変。
	EXPECT_EQ(holder->_anchor, targetEntity);
	EXPECT_EQ(holder->_target.Resolve(src), target);
}

TEST(ObjectRefPropertyTest, CookedSpawnResolvesLocalIdsIncludingForwardOnes)
{
	// cooked(v4)を手で書く: entity 1 = holder(参照元)、entity 2 = target(参照先。**後ろに並ぶ**)。
	// 参照プロパティは cooked local id で入っている(cook host が JSON の id を素通しで書く形と同じ)。
	BinaryWriter writer{ kCookedEntitiesVersion };
	{
		uint32_t magic{ kCookedEntitiesMagic }; // 'ZPFB'
		uint32_t version{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2(PrefabInstantiator.h)
		uint32_t dependencyCount{ 0 };
		uint32_t entityCount{ 2 };
		writer(magic, version, dependencyCount, entityCount);

		// 書き出し用: 「cooked local id をそのまま id として書く」対応を、仮のハンドルで張る。
		World scratch{};
		const EntityHandle scratchHolder{ scratch.CreateEntity("h") };
		const EntityHandle scratchTarget{ scratch.CreateEntity("t") };
		auto* scratchTargetComponent{ new RefTargetComponent() };
		scratch.GetEntity(scratchTarget)->AddComponent(scratchTargetComponent);
		ObjectRefResolver ids{};
		ids.RegisterEntity(1, scratchHolder);
		ids.RegisterEntity(2, scratchTarget);
		ids.RegisterComponent(20, scratchTargetComponent->GetComponentHandle());

		{
			uint64_t localId{ 1 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{ u8"holder" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 1 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String type{ u8"RefHolderComponent" };
			uint64_t componentLocalId{ 10 };
			writer(type, componentLocalId);
			RefHolderComponent holder{};
			holder._anchor = scratchTarget;
			holder._any = scratchTargetComponent->GetComponentHandle();
			holder._target = TComponentHandle<RefTargetComponent>{ scratchTargetComponent->GetComponentHandle() };
			holder._anchors = { scratchHolder, scratchTarget };
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(&holder, RefHolderComponent::StaticTypeInfo(), &ids) }; writer(cookedFields); }
		}
		{
			uint64_t localId{ 2 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 1 };
			String name{ u8"target" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 1 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String type{ u8"RefTargetComponent" };
			uint64_t componentLocalId{ 20 };
			writer(type, componentLocalId);
			RefTargetComponent target{};
			target._tag = 7;
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(&target, RefTargetComponent::StaticTypeInfo(), &ids) }; writer(cookedFields); }
		}
	}
	const Span<const std::byte> data{ writer.GetData() };
	const std::vector<std::byte> cooked{ data.begin(), data.end() };

	// 同じ cooked を 2 回 spawn する: 各個体は自分の中を指す(cooked local id は個体間で同じ値)。
	World world{};
	ResourceManager resources{};
	ResPrefab prefab{};
	prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });
	const PrefabSpawnResult first{ SpawnLevel(world, resources, prefab) };
	const PrefabSpawnResult second{ SpawnLevel(world, resources, prefab) };
	ASSERT_EQ(first.entities.size(), 2u);
	ASSERT_EQ(second.entities.size(), 2u);

	for (const PrefabSpawnResult* spawned : { &first, &second })
	{
		const EntityHandle holderEntity{ spawned->entities[0] };
		const EntityHandle targetEntity{ spawned->entities[1] };
		RefHolderComponent* holder{ world.GetEntity(holderEntity)->FindComponentByType<RefHolderComponent>() };
		RefTargetComponent* target{ world.GetEntity(targetEntity)->FindComponentByType<RefTargetComponent>() };
		ASSERT_NE(holder, nullptr);
		ASSERT_NE(target, nullptr);
		EXPECT_EQ(holder->_anchor, targetEntity);
		EXPECT_EQ(holder->_any.Resolve(world), target);
		EXPECT_EQ(holder->_target.Resolve(world), target);
		ASSERT_EQ(holder->_anchors.size(), 2u);
		EXPECT_EQ(holder->_anchors[0], holderEntity);
		EXPECT_EQ(holder->_anchors[1], targetEntity);
	}
	EXPECT_NE(first.entities[1], second.entities[1]);
}

TEST(ObjectRefPropertyTest, LiveSyncDocumentAppliesReferencesThroughTranslator)
{
	// エディタ同期(SceneSync)の値の運び方: ZTFS v2 の名前キー doc。オブジェクト参照は wire ObjectRef(16B)
	// { low = entityId, high = componentId }(エディタのセッション id)で入り、受信側の変換器がハンドルへ直す。
	World world{};
	ResourceManager resources{};
	const EntityHandle holderEntity{ world.CreateEntity("holder") };
	const EntityHandle targetEntity{ world.CreateEntity("target") };
	auto* target{ new RefTargetComponent() };
	world.GetEntity(targetEntity)->AddComponent(target);
	auto* holder{ new RefHolderComponent() };
	world.GetEntity(holderEntity)->AddComponent(holder);

	std::vector<uint8_t> doc{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2
	const auto writeRef = [&doc](const char* name, const uint64_t entityId, const uint64_t componentId)
	{
		const size_t length{ std::strlen(name) };
		doc.push_back(static_cast<uint8_t>(length));
		doc.insert(doc.end(), name, name + length);
		doc.push_back(16); // wire ObjectRef
		doc.push_back(16); // length
		const uint64_t ids[2]{ entityId, componentId };
		const auto* bytes{ reinterpret_cast<const uint8_t*>(ids) };
		doc.insert(doc.end(), bytes, bytes + sizeof(ids));
	};
	writeRef("_anchor", 200, 0);
	writeRef("_target", 200, 77);
	writeRef("_any", 999, 999); // 受信側がまだ知らない id
	const Span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(doc.data()), doc.size() };

	// 引き当てなし: 参照フィールドには触らない(生の id をハンドルとして書き込まない)。
	holder->_anchor = holderEntity;
	ASSERT_TRUE(ReadComponentValues(holder, RefHolderComponent::StaticTypeInfo(), bytes, ComponentValueSource{ nullptr, &resources }));
	EXPECT_EQ(holder->_anchor, holderEntity);

	// 引き当てあり: 知っている id はハンドルへ、知らない id は無効へ(その場で引く)。
	ObjectRefResolver refs{};
	refs.RegisterEntity(200, targetEntity);
	refs.RegisterComponent(77, target->GetComponentHandle());
	holder->_any = target->GetComponentHandle(); // 前の値が残らないことの確認用
	ASSERT_TRUE(ReadComponentValues(holder, RefHolderComponent::StaticTypeInfo(), bytes, ComponentValueSource{ &refs, &resources }));
	EXPECT_EQ(holder->_anchor, targetEntity);
	EXPECT_EQ(holder->_target.Resolve(world), target);
	EXPECT_FALSE(holder->_any.IsValid());
}

TEST(ObjectRefPropertyTest, SelfAndMutualTypeReferencesRegisterAndResolve)
{
	// 型制約が登録中の型自身(自己参照)/ 互いを指し合う型(相互参照)でも、型の登録が止まらない。
	// (このテストプロセスが起動できている時点で静的登録は通っている。ここでは制約が正しく引けることを確かめる。)
	const ReflectedField* next{ FindField(SelfRefComponent::StaticTypeInfo(), u8"_next") };
	ASSERT_NE(next, nullptr);
	EXPECT_EQ(next->type.kind, ReflectedKind::ComponentRef);
	EXPECT_EQ(next->type.GetComponentRefType(), &SelfRefComponent::StaticTypeInfo());

	const ReflectedField* a{ FindField(MutualAComponent::StaticTypeInfo(), u8"_partner") };
	const ReflectedField* b{ FindField(MutualBComponent::StaticTypeInfo(), u8"_partner") };
	ASSERT_NE(a, nullptr);
	ASSERT_NE(b, nullptr);
	EXPECT_EQ(a->type.GetComponentRefType(), &MutualBComponent::StaticTypeInfo());
	EXPECT_EQ(b->type.GetComponentRefType(), &MutualAComponent::StaticTypeInfo());

	// 実体の復元: 自己参照(自分自身)と循環(A → B → A)を World の複製で引き直せる。
	World src{};
	const EntityHandle first{ src.CreateEntity("first") };
	const EntityHandle second{ src.CreateEntity("second") };
	auto* firstNode{ new SelfRefComponent() };
	auto* secondNode{ new SelfRefComponent() };
	src.GetEntity(first)->AddComponent(firstNode);
	src.GetEntity(second)->AddComponent(secondNode);
	firstNode->_next = TComponentHandle<SelfRefComponent>{ secondNode->GetComponentHandle() };
	secondNode->_next = TComponentHandle<SelfRefComponent>{ secondNode->GetComponentHandle() }; // 自分自身
	auto* mutualA{ new MutualAComponent() };
	auto* mutualB{ new MutualBComponent() };
	src.GetEntity(first)->AddComponent(mutualA);
	src.GetEntity(second)->AddComponent(mutualB);
	mutualA->_partner = TComponentHandle<MutualBComponent>{ mutualB->GetComponentHandle() };
	mutualB->_partner = TComponentHandle<MutualAComponent>{ mutualA->GetComponentHandle() };

	World dst{};
	const std::vector<EntityHandleRemap> remap{ CloneWorld(src, dst) };
	ASSERT_EQ(remap.size(), 2u);
	EntityHandle dstFirst{};
	EntityHandle dstSecond{};
	for (const EntityHandleRemap& pair : remap)
	{
		if (pair.src == first) { dstFirst = pair.dst; }
		if (pair.src == second) { dstSecond = pair.dst; }
	}
	SelfRefComponent* dstFirstNode{ dst.GetEntity(dstFirst)->FindComponentByType<SelfRefComponent>() };
	SelfRefComponent* dstSecondNode{ dst.GetEntity(dstSecond)->FindComponentByType<SelfRefComponent>() };
	ASSERT_NE(dstFirstNode, nullptr);
	ASSERT_NE(dstSecondNode, nullptr);
	EXPECT_EQ(dstFirstNode->_next.Resolve(dst), dstSecondNode);
	EXPECT_EQ(dstSecondNode->_next.Resolve(dst), dstSecondNode); // 自己参照
	MutualAComponent* dstA{ dst.GetEntity(dstFirst)->FindComponentByType<MutualAComponent>() };
	MutualBComponent* dstB{ dst.GetEntity(dstSecond)->FindComponentByType<MutualBComponent>() };
	ASSERT_NE(dstA, nullptr);
	ASSERT_NE(dstB, nullptr);
	EXPECT_EQ(dstA->_partner.Resolve(dst), dstB);
	EXPECT_EQ(dstB->_partner.Resolve(dst), dstA); // 循環
}

TEST(ObjectRefPropertyTest, SameTypeComponentsStaySeparateIndividuals)
{
	// 同じ Entity に同じ型のコンポーネントが 2 個(cooked id 20 / 21)。参照は **2 個目**(21)を指す。
	// 型で引く(最初の一致)実装だと 1 個目へ潰れる / 1 個目を指してしまう —— 個体は id / ハンドルで識別する。
	BinaryWriter writer{ kCookedEntitiesVersion };
	{
		uint32_t magic{ kCookedEntitiesMagic }; // 'ZPFB'
		uint32_t version{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2(PrefabInstantiator.h)
		uint32_t dependencyCount{ 0 };
		uint32_t entityCount{ 2 };
		writer(magic, version, dependencyCount, entityCount);

		World scratch{};
		const EntityHandle scratchHolder{ scratch.CreateEntity("h") };
		const EntityHandle scratchTarget{ scratch.CreateEntity("t") };
		auto* scratchFirst{ new RefTargetComponent() };
		auto* scratchSecond{ new RefTargetComponent() };
		scratch.GetEntity(scratchTarget)->AddComponent(scratchFirst);
		scratch.GetEntity(scratchTarget)->AddComponent(scratchSecond);
		ObjectRefResolver ids{};
		ids.RegisterEntity(1, scratchHolder);
		ids.RegisterEntity(2, scratchTarget);
		ids.RegisterComponent(20, scratchFirst->GetComponentHandle());
		ids.RegisterComponent(21, scratchSecond->GetComponentHandle());

		{
			uint64_t localId{ 1 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{ u8"holder" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 1 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String type{ u8"RefHolderComponent" };
			uint64_t componentLocalId{ 10 };
			writer(type, componentLocalId);
			RefHolderComponent holder{};
			holder._any = scratchFirst->GetComponentHandle();
			holder._target = TComponentHandle<RefTargetComponent>{ scratchSecond->GetComponentHandle() };
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(&holder, RefHolderComponent::StaticTypeInfo(), &ids) }; writer(cookedFields); }
		}
		{
			uint64_t localId{ 2 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 1 };
			String name{ u8"target" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 2 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			for (const auto& [componentLocalId, tag] : { std::pair<uint64_t, int32_t>{ 20, 7 }, std::pair<uint64_t, int32_t>{ 21, 8 } })
			{
				String type{ u8"RefTargetComponent" };
				uint64_t id{ componentLocalId };
				writer(type, id);
				RefTargetComponent target{};
				target._tag = tag;
				{ std::vector<std::byte> cookedFields{ WriteComponentValues(&target, RefTargetComponent::StaticTypeInfo(), &ids) }; writer(cookedFields); }
			}
		}
	}
	const Span<const std::byte> data{ writer.GetData() };
	const std::vector<std::byte> cooked{ data.begin(), data.end() };

	World world{};
	ResourceManager resources{};
	ResPrefab prefab{};
	prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });
	const PrefabSpawnResult spawned{ SpawnLevel(world, resources, prefab) };
	ASSERT_EQ(spawned.entities.size(), 2u);

	const auto tagsOf = [](World& in, EntityHandle entity)
	{
		std::vector<int32_t> tags{};
		in.GetEntity(entity)->ForEachComponent([&](EntityComponent& component)
			{
				if (const RefTargetComponent* target{ Cast<RefTargetComponent>(&component) })
				{
					tags.push_back(target->_tag);
				}
			});
		return tags;
	};
	// record 1 個 = 個体 1 個(同型の 2 個目が 1 個目へ潰れない)。
	EXPECT_EQ(tagsOf(world, spawned.entities[1]), (std::vector<int32_t>{ 7, 8 }));

	RefHolderComponent* holder{ world.GetEntity(spawned.entities[0])->FindComponentByType<RefHolderComponent>() };
	ASSERT_NE(holder, nullptr);
	ASSERT_NE(holder->_any.Resolve(world), nullptr);
	ASSERT_NE(holder->_target.Resolve(world), nullptr);
	EXPECT_EQ(static_cast<RefTargetComponent*>(holder->_any.Resolve(world))->_tag, 7);
	EXPECT_EQ(holder->_target.Resolve(world)->_tag, 8); // 2 個目を指したまま

	// 複製(二世界 PIE)も個体ごと。対応表は個体 1 個につき 1 行で、参照は複製先の 2 個目を指す。
	World dst{};
	std::vector<ComponentHandleRemap> componentRemap{};
	const std::vector<EntityHandleRemap> remap{ CloneWorld(world, dst, &componentRemap) };
	ASSERT_EQ(remap.size(), 2u);
	EXPECT_EQ(componentRemap.size(), 3u); // holder 1 + target 2
	EXPECT_EQ(tagsOf(dst, remap[1].dst), (std::vector<int32_t>{ 7, 8 }));
	RefHolderComponent* dstHolder{ dst.GetEntity(remap[0].dst)->FindComponentByType<RefHolderComponent>() };
	ASSERT_NE(dstHolder, nullptr);
	ASSERT_NE(dstHolder->_target.Resolve(dst), nullptr);
	EXPECT_EQ(dstHolder->_target.Resolve(dst)->_tag, 8);
	for (const ComponentHandleRemap& pair : componentRemap)
	{
		EXPECT_NE(pair.src.Resolve(world), nullptr);
		EXPECT_NE(pair.dst.Resolve(dst), nullptr);
	}
}

TEST(ObjectRefPropertyTest, DisallowMultipleTypesAreNotDuplicated)
{
	// 既定は複数可。ZNCLASS(DisallowMultiple) を名乗る型(Entity の位置 = TransformComponent)だけが 1 個まで。
	EXPECT_TRUE(TransformComponent::StaticTypeInfo().DeclaresDisallowMultiple());
	EXPECT_EQ(RefTargetComponent::StaticTypeInfo().FindDisallowMultipleRoot(), nullptr);

	World world{};
	Entity* entity{ world.GetEntity(world.CreateEntity("e")) };
	ASSERT_NE(entity, nullptr);
	EntityComponent* first{ entity->CreateComponent(&TransformComponent::StaticTypeInfo()) };
	ASSERT_NE(first, nullptr);
	// 2 個目は作らない(作る入口が守る)。同じ実型なら既存の 1 個へまとめる(データに 2 個目が居ても値を取りこぼさない)。
	EXPECT_EQ(entity->CreateComponent(&TransformComponent::StaticTypeInfo()), first);

	// 複数可の型は足すたびに別の個体。
	EntityComponent* a{ entity->CreateComponent(&RefTargetComponent::StaticTypeInfo()) };
	EntityComponent* b{ entity->CreateComponent(&RefTargetComponent::StaticTypeInfo()) };
	ASSERT_NE(a, nullptr);
	ASSERT_NE(b, nullptr);
	EXPECT_NE(a, b);
	EXPECT_NE(a->GetComponentHandle(), b->GetComponentHandle());

	// 個体を指定して外す: 残るのはもう片方(もう居ない個体の指定は何もしない)。
	const ComponentHandle removed{ a->GetComponentHandle() };
	entity->DestroyComponentImmediate(removed);
	entity->DestroyComponentImmediate(removed);
	EXPECT_EQ(entity->FindComponentByType<RefTargetComponent>(), b);
}
