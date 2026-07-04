#pragma once
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef>     // std::nullptr_t
#include <type_traits> // std::is_base_of_v

namespace zen
{
	/**
	* UE の TSubclassOf<T> 相当。「T もしくはその派生の型」という制約付きで型情報(TypeInfo)を
	* <b>値として</b>保持する型安全ラッパ。代入時に IsChildOf(自身含む反射的判定)で検証し、制約を外れる型は
	* nullptr にする。素の const TypeInfo* を渡すより「この基底の派生型」という意図が型に出る。
	*
	* 例:
	*   TSubclassOf<LightComponent> kind{ PointLightComponent::StaticTypeInfo() }; // OK(派生)
	*   TSubclassOf<LightComponent> bad{ StaticMeshComponent::StaticTypeInfo() };  // → nullptr(無関係)
	*   EntityComponent* c{ entity.CreateComponent(kind) }; // const TypeInfo* へ暗黙変換して渡せる
	*
	* T は StaticTypeInfo() を持つリフレクション型(ZEN_REFLECT_BODY 済みのクラス)であること。
	*/
	template<ReflectedStruct T>
	class TSubclassOf
	{
	public:
		TSubclassOf() = default;
		TSubclassOf(std::nullptr_t) noexcept {}

		/** 具体型の TypeInfo から。T(自身含む)の派生でなければ nullptr(UE 準拠の安全代入)。 */
		TSubclassOf(const TypeInfo& typeInfo) noexcept
			: _typeInfo{ typeInfo.IsChildOf(T::StaticTypeInfo()) ? &typeInfo : nullptr }
		{
		}

		TSubclassOf(const TypeInfo* typeInfo) noexcept
			: _typeInfo{ (typeInfo != nullptr && typeInfo->IsChildOf(T::StaticTypeInfo())) ? typeInfo : nullptr }
		{
		}

		/** 共変コピー: TSubclassOf<U>(U は T の派生)→ TSubclassOf<T>。制約は静的に保証されるので無検査。 */
		template<typename U>
			requires std::is_base_of_v<T, U>
		TSubclassOf(const TSubclassOf<U>& other) noexcept
			: _typeInfo{ other.Get() }
		{
		}

		/** 保持する型情報(制約を満たさなければ nullptr)。 */
		[[nodiscard]] const TypeInfo* Get() const noexcept { return _typeInfo; }

		/** const TypeInfo* を要求する API(Entity::CreateComponent 等)へそのまま渡す/bool 文脈で有効判定。 */
		[[nodiscard]] operator const TypeInfo*() const noexcept { return _typeInfo; }

		/** subclass->GetName() のように型情報メンバへ直接アクセスする。 */
		[[nodiscard]] const TypeInfo* operator->() const noexcept { return _typeInfo; }

		[[nodiscard]] bool operator==(const TSubclassOf&) const noexcept = default;

	private:
		const TypeInfo* _typeInfo{ nullptr };
	};
}
