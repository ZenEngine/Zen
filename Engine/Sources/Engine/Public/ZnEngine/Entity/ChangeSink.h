#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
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

	/** sink が引き取る 1 件: entity と、その entity に積まれた変更の種類の OR、子孫まで再導出が要るか。 */
	struct EntityChangeRecord final
	{
		EntityHandle entity{};
		ChangeKind kind{ ChangeKind::None };
		bool subtree{ false }; // Transform の変更・親替え・Transform の削除 = 子孫のワールド姿勢も変わる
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
