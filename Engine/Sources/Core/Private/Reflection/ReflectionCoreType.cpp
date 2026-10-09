#include <ZnCore/CoreApi.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Color.h>

// Core の数学型の「非侵入リフレクション」(metareflect 方式)。型にメンバ(StaticTypeInfo)を足さず、
// GetExternalTypeInfo<T>() の明示的特殊化として TypeInfo を提供する。primary は TypeInfo.h で宣言のみ・
// 定義なし。利用側は本 .cpp を知らなくてよく(専用ヘッダ不要)、Vector3f/Quaternion を持つ型を reflect
// するとリンカがここへ解決する。
// 成分は private だが、offset は標準レイアウト上の既知値を手書きするため private アクセス不要(offsetof も使わない)。
// 成分は float のみ=対応型。Core は Debug=DLL / Profile・Retail=whole-archive なので登録子は確実に走る。
namespace zen
{
	namespace
	{
		// 手書き offset の前提(標準レイアウト・パディング無し)を保証する。
		static_assert(sizeof(Vector2f) == 2 * sizeof(float), "Vector2f の手動 offset 前提(密な float2)が崩れた");
		static_assert(sizeof(Vector3f) == 3 * sizeof(float), "Vector3f の手動 offset 前提(密な float3)が崩れた");
		static_assert(sizeof(Quaternion) == 4 * sizeof(float), "Quaternion の手動 offset 前提(密な float4)が崩れた");
		static_assert(sizeof(Vector4f) == 4 * sizeof(float), "Vector4f の手動 offset 前提(密な float4)が崩れた");
		static_assert(sizeof(LinearColor) == 4 * sizeof(float), "LinearColor の手動 offset 前提(密な float4 RGBA)が崩れた");

		[[nodiscard]] const TypeInfo& BuildVector2fTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ u8"Vector2f", sizeof(Vector2f), alignof(Vector2f) };
				builder.SetOps<Vector2f>();
				builder.AddField(u8"_x", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_y", 4u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}

		[[nodiscard]] const TypeInfo& BuildVector3fTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ u8"Vector3f", sizeof(Vector3f), alignof(Vector3f) };
				builder.SetOps<Vector3f>();
				builder.AddField(u8"_x", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_y", 4u, static_cast<float*>(nullptr));
				builder.AddField(u8"_z", 8u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}

		[[nodiscard]] const TypeInfo& BuildVector4fTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ u8"Vector4f", sizeof(Vector4f), alignof(Vector4f) };
				builder.SetOps<Vector4f>();
				builder.AddField(u8"_x", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_y", 4u, static_cast<float*>(nullptr));
				builder.AddField(u8"_z", 8u, static_cast<float*>(nullptr));
				builder.AddField(u8"_w", 12u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}

		[[nodiscard]] const TypeInfo& BuildQuaternionTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ u8"Quaternion", sizeof(Quaternion), alignof(Quaternion) };
				builder.SetOps<Quaternion>();
				builder.AddField(u8"_x", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_y", 4u, static_cast<float*>(nullptr));
				builder.AddField(u8"_z", 8u, static_cast<float*>(nullptr));
				builder.AddField(u8"_w", 12u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}

		[[nodiscard]] const TypeInfo& BuildLinearColorTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ u8"LinearColor", sizeof(LinearColor), alignof(LinearColor) };
				builder.SetOps<LinearColor>();
				builder.AddField(u8"_r", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_g", 4u, static_cast<float*>(nullptr));
				builder.AddField(u8"_b", 8u, static_cast<float*>(nullptr));
				builder.AddField(u8"_a", 12u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}
	}

	// GetExternalTypeInfo<T>() の明示的特殊化。ZNCORE_API で export し、他モジュール(Engine 等)の
	// 翻訳単位からの呼び出しをリンカが解決できるようにする。
	template<>
	ZNCORE_API const TypeInfo& GetExternalTypeInfo<Vector2f>() { return BuildVector2fTypeInfo(); }

	template<>
	ZNCORE_API const TypeInfo& GetExternalTypeInfo<Vector3f>() { return BuildVector3fTypeInfo(); }

	template<>
	ZNCORE_API const TypeInfo& GetExternalTypeInfo<Vector4f>() { return BuildVector4fTypeInfo(); }

	template<>
	ZNCORE_API const TypeInfo& GetExternalTypeInfo<Quaternion>() { return BuildQuaternionTypeInfo(); }

	template<>
	ZNCORE_API const TypeInfo& GetExternalTypeInfo<LinearColor>() { return BuildLinearColorTypeInfo(); }

	namespace
	{
		// 起動時に TypeRegistry へ登録(FindByName/列挙用)。
		const TypeRegistrar s_vector2fRegistrar{ &GetExternalTypeInfo<Vector2f> };
		const TypeRegistrar s_vector3fRegistrar{ &GetExternalTypeInfo<Vector3f> };
		const TypeRegistrar s_vector4fRegistrar{ &GetExternalTypeInfo<Vector4f> };
		const TypeRegistrar s_quaternionRegistrar{ &GetExternalTypeInfo<Quaternion> };
		const TypeRegistrar s_linearColorRegistrar{ &GetExternalTypeInfo<LinearColor> };
	}
}

// この TU の静的登録子を消させないリンクアンカー(<Module>Module.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(CoreReflectionCoreType)
