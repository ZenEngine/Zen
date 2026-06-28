#include <ZnCore/Reflection/ReflectionCoreType.h>

// Core の数学型の「非侵入リフレクション」。型にメンバ(StaticTypeInfo)を足さず、TExternalTypeInfo 特殊化で提供する。
// 成分は private だが、offset は標準レイアウト上の既知値を手書きするため private アクセス不要(offsetof も使わない)。
// 成分は float のみ=対応型。Core は Debug=DLL / Profile・Retail=whole-archive なので登録子は確実に走る。
namespace zen
{
	namespace
	{
		// 手書き offset の前提(標準レイアウト・パディング無し)を保証する。
		static_assert(sizeof(Vector3f) == 3 * sizeof(float), "Vector3f の手動 offset 前提(密な float3)が崩れた");
		static_assert(sizeof(Quaternion) == 4 * sizeof(float), "Quaternion の手動 offset 前提(密な float4)が崩れた");

		[[nodiscard]] const TypeInfo& BuildVector3fTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ reinterpret_cast<const char8_t*>("Vector3f"), sizeof(Vector3f), alignof(Vector3f) };
				builder.SetOps<Vector3f>();
				builder.AddField(u8"_x", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_y", 4u, static_cast<float*>(nullptr));
				builder.AddField(u8"_z", 8u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}

		[[nodiscard]] const TypeInfo& BuildQuaternionTypeInfo()
		{
			static const TypeInfo info{ []()
			{
				TypeInfoBuilder builder{ reinterpret_cast<const char8_t*>("Quaternion"), sizeof(Quaternion), alignof(Quaternion) };
				builder.SetOps<Quaternion>();
				builder.AddField(u8"_x", 0u, static_cast<float*>(nullptr));
				builder.AddField(u8"_y", 4u, static_cast<float*>(nullptr));
				builder.AddField(u8"_z", 8u, static_cast<float*>(nullptr));
				builder.AddField(u8"_w", 12u, static_cast<float*>(nullptr));
				return builder.Build();
			}() };
			return info;
		}

		// 起動時に TypeRegistry へ登録(FindByName/列挙用)。
		const TypeRegistrar s_vector3fRegistrar{ &TExternalTypeInfo<Vector3f>::Get };
		const TypeRegistrar s_quaternionRegistrar{ &TExternalTypeInfo<Quaternion>::Get };
	}

	const TypeInfo& TExternalTypeInfo<Vector3f>::Get() { return BuildVector3fTypeInfo(); }
	const TypeInfo& TExternalTypeInfo<Quaternion>::Get() { return BuildQuaternionTypeInfo(); }
}
