#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>

namespace zen
{
	/**
	* 変更の種類(Docs/Design/ComponentBinding.md R2)。ビット和。
	*  - Transform : 姿勢だけ(TransformComponent のセッター・物理の書き戻し・親替え)。消費者は姿勢の更新だけで済ませられる
	*  - Fields    : 値(それ以外のセッター・reflection 適用)。消費者は値の差し替え(upsert)
	*  - Structure : コンポーネントの追加・削除・資産の差し替え・可視性。消費者は作り直し
	* 伝播範囲(その entity だけ / 子孫まで)は Kind とは独立の軸(<see cref="EntityChangeRecord::subtree"/>)。
	*/
	enum class ChangeKind : uint8_t
	{
		None = 0,
		Transform = 1u << 0,
		Fields = 1u << 1,
		Structure = 1u << 2,
	};

	[[nodiscard]] constexpr ChangeKind operator|(const ChangeKind a, const ChangeKind b) noexcept
	{
		return static_cast<ChangeKind>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
	}

	[[nodiscard]] constexpr ChangeKind operator&(const ChangeKind a, const ChangeKind b) noexcept
	{
		return static_cast<ChangeKind>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
	}

	inline ChangeKind& operator|=(ChangeKind& a, const ChangeKind b) noexcept
	{
		a = a | b;
		return a;
	}

	/** mask のどれかのビットが立っているか。 */
	[[nodiscard]] constexpr bool HasAnyChange(const ChangeKind value, const ChangeKind mask) noexcept
	{
		return (value & mask) != ChangeKind::None;
	}

	/** 変わったコンポーネント 1 つ(ComponentHandle の serial と、そのコンポーネントに積まれた変更の種類の OR)。 */
	struct ComponentChange final
	{
		uint64_t component{ 0 }; // ComponentHandle::serial(遅延破棄をまたいでも死なない識別。ポインタは持たない)
		ChangeKind kind{ ChangeKind::None };
	};

	/**
	* sink が引き取る 1 件 = Entity 1 つに積まれた変更。印はコンポーネントごとに付く(`EntityComponent::MarkChanged`)ので、
	* 記録もコンポーネントごとに持つ(どの部品が変わったかを消費者が知れる。描画は変わった部品の binder だけ、物理は
	* 自分の部品が入っていなければ署名を計算しない)。Entity 単位の外枠は残す(伝播範囲 subtree と、Entity ごとに独立な処理)。
	*
	*  - kind      : Entity に積まれた変更の種類の OR。Transform は「Entity のワールド姿勢が変わった」= 全コンポーネントに効く
	*  - subtree   : 子孫のワールド姿勢も変わる(Transform の変更・親替え・Transform の削除)
	*  - entityWide: コンポーネントを特定できない変更(親替え・DestroyComponent・可視性・外部の明示無効化 = World::AddChangedEntity)
	*                か、変わった部品が kMaxComponents を超えた。全コンポーネントが kind で変わったとみなす(安全側)
	*  - components: 変わった部品(entityWide でないときの真実。同じ部品は 1 件に OR)
	* 消費者は <see cref="KindFor"/> で部品ごとの種類を引く(None = その部品は触らなくてよい)。
	*/
	struct EntityChangeRecord final
	{
		static constexpr uint32_t kMaxComponents{ 6 }; // 超えたら entityWide(典型 = Transform + 描画 + 剛体 + collider + 制御 + スクリプト)

		EntityHandle entity{};
		ChangeKind kind{ ChangeKind::None };
		bool subtree{ false };
		bool entityWide{ false };
		uint8_t componentCount{ 0 };
		ComponentChange components[kMaxComponents]{};

		/** コンポーネントを特定できない変更の 1 件(全コンポーネントが kind で変わった扱い)。 */
		[[nodiscard]] static EntityChangeRecord EntityWide(const EntityHandle entity, const ChangeKind kind, const bool subtree) noexcept
		{
			EntityChangeRecord record{};
			record.entity = entity;
			record.kind = kind;
			record.subtree = subtree;
			record.entityWide = true;
			return record;
		}

		/** 1 件積む(無ければ挿入・あれば OR)。componentSerial 0 = コンポーネントを特定できない(entityWide)。 */
		void Add(const ChangeKind addedKind, const bool addedSubtree, const uint64_t componentSerial) noexcept
		{
			kind |= addedKind;
			subtree = subtree || addedSubtree;
			if (componentSerial == 0)
			{
				entityWide = true;
				componentCount = 0; // 列挙は意味を失う(全部が kind)
				return;
			}
			if (entityWide)
			{
				return; // 全部変わった扱いが既に立っている(部品の列挙は意味を持たない)
			}
			for (uint8_t i{ 0 }; i < componentCount; ++i)
			{
				if (components[i].component == componentSerial)
				{
					components[i].kind |= addedKind;
					return;
				}
			}
			if (componentCount == kMaxComponents)
			{
				entityWide = true; // 上限超過 = 安全側へ(Entity 丸ごと)
				componentCount = 0;
				return;
			}
			components[componentCount] = ComponentChange{ componentSerial, addedKind };
			++componentCount;
		}

		/** 別の記録を併合する(結線要求の表など、同じ Entity の記録を後から足すとき)。 */
		void Merge(const EntityChangeRecord& other) noexcept
		{
			if (other.entityWide)
			{
				Add(other.kind, other.subtree, 0);
				return;
			}
			kind |= other.kind;
			subtree = subtree || other.subtree;
			for (uint8_t i{ 0 }; i < other.componentCount; ++i)
			{
				Add(other.components[i].kind, false, other.components[i].component);
			}
		}

		/** 変わった部品の一覧(entityWide なら空 = 列挙の代わりに全部が kind)。 */
		[[nodiscard]] Span<const ComponentChange> Components() const noexcept
		{
			return Span<const ComponentChange>{ components, componentCount };
		}

		/**
		* 部品 1 つに効く変更の種類。entityWide なら kind。列挙にあればその種類、無ければ None。
		* どちらにも Entity の Transform ビットが加わる(ワールド姿勢の変更は全部品に効く)。None = その部品は触らなくてよい。
		*/
		[[nodiscard]] ChangeKind KindFor(const uint64_t componentSerial) const noexcept
		{
			if (entityWide)
			{
				return kind;
			}
			ChangeKind result{ kind & ChangeKind::Transform };
			for (uint8_t i{ 0 }; i < componentCount; ++i)
			{
				if (components[i].component == componentSerial)
				{
					result |= components[i].kind;
					break;
				}
			}
			return result;
		}

		/** 部品そのものが変わったか(Transform ビットの波及は数えない。物理が「自分の部品が変わったか」を見る用)。 */
		[[nodiscard]] bool ComponentChanged(const uint64_t componentSerial) const noexcept
		{
			if (entityWide)
			{
				return true;
			}
			for (uint8_t i{ 0 }; i < componentCount; ++i)
			{
				if (components[i].component == componentSerial)
				{
					return true;
				}
			}
			return false;
		}
	};

	/**
	* 変更の消費者の識別(Docs/Design/ComponentBinding.md R3)。
	*
	* World は sink ごとに**未消費の表**(entity → 変更の OR)を持ち、EntityComponent::MarkChanged / World::AddChangedEntity が
	* 全 sink の表へ「無ければ挿入・あれば OR」する。sink は自分の位相で <see cref="World::TakeChanges"/> で表を丸ごと引き取る。
	* dedup は sink の未消費表の単位 = sink A が引き取った後に同じ tick で再び変わっても A の表へ再び入る(単一消費者の
	* 「同じ tick は 1 回だけ積む」では、位相の違う複数の消費者が消費と消費の間の変更を取りこぼす)。
	*
	* 購読は RAII(所有側が ctor で <see cref="World::SubscribeChanges"/>・dtor で Unsubscribe)。World dtor は購読が
	* 残っていると ZEN_CHECK(観測者と同じ契約)。識別はこのオブジェクトのアドレス。
	*/
	class ZNENGINE_API ChangeSink // 他 DLL(RenderIntegration)の公開クラスの基底になる = エクスポート(C4275)
	{
	public:
		ChangeSink() = default;
		virtual ~ChangeSink() = default;
		ChangeSink(const ChangeSink&) = delete;
		ChangeSink& operator=(const ChangeSink&) = delete;
	};
}
