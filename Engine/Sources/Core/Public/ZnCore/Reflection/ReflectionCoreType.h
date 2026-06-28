#pragma once
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>

namespace zen
{
	// 非侵入リフレクション特殊化: 数学型にメンバ(StaticTypeInfo)を足さずに reflect 可能にする。
	// Vector3f/Quaternion をフィールド/引数として reflect する側は本ヘッダを include すること。
	// Get() の定義(TypeInfo 構築 + 登録)は ReflectionCoreType.cpp。

	template<>
	struct TExternalTypeInfo<Vector3f>
	{
		static constexpr bool value = true;
		[[nodiscard]] ZNCORE_API static const TypeInfo& Get();
	};

	template<>
	struct TExternalTypeInfo<Quaternion>
	{
		static constexpr bool value = true;
		[[nodiscard]] ZNCORE_API static const TypeInfo& Get();
	};
}
