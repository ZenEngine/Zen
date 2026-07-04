#pragma once
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	/**
	* UE の `Cast<T>` 相当。reflection(`GetTypeInfo()` の動的型 + `TypeInfo::IsChildOf`)で判定する
	* RTTI 無しの安全ダウンキャスト。対象は `ZEN_REFLECT_BODY` を持つ型(単一継承前提なので
	* `static_cast` で offset 調整不要)。型不一致/nullptr は nullptr。アップキャストも同式で成立
	* (IsChildOf が反射的+チェーン照合のため)。非 reflected 型に使うとコンパイルエラー(誤用防止)。
	*
	*   if (LightComponent* light{ Cast<LightComponent>(&component) }) { ... }
	*/
	template<typename TTo, typename TFrom>
	[[nodiscard]] TTo* Cast(TFrom* object) noexcept
	{
		return (object != nullptr && object->GetTypeInfo().IsChildOf(TTo::StaticTypeInfo()))
			? static_cast<TTo*>(object) : nullptr;
	}

	template<typename TTo, typename TFrom>
	[[nodiscard]] const TTo* Cast(const TFrom* object) noexcept
	{
		return (object != nullptr && object->GetTypeInfo().IsChildOf(TTo::StaticTypeInfo()))
			? static_cast<const TTo*>(object) : nullptr;
	}
}
