#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <gtest/gtest.h>

// reflection ベースの UE 風 Cast<T> / IsChildOf / インスタンス IsA<T> の検証。
// 3 階層(Base ← Mid ← Derived)+ 無関係な兄弟(Sibling)で、動的型・方向・反射性を確かめる。
namespace
{
	class CastProbeBase
	{
		ZEN_REFLECT_BODY()
	public:
		virtual ~CastProbeBase() = default;
	};

	class CastProbeMid : public CastProbeBase
	{
		ZEN_REFLECT_BODY()
	};

	class CastProbeDerived : public CastProbeMid
	{
		ZEN_REFLECT_BODY()
	};

	class CastProbeSibling : public CastProbeBase
	{
		ZEN_REFLECT_BODY()
	};

	ZEN_BEGIN_REFLECT(CastProbeBase)
	ZEN_END_REFLECT(CastProbeBase)

	ZEN_BEGIN_REFLECT(CastProbeMid)
		ZEN_REFLECT_SUPER(CastProbeBase)
	ZEN_END_REFLECT(CastProbeMid)

	ZEN_BEGIN_REFLECT(CastProbeDerived)
		ZEN_REFLECT_SUPER(CastProbeMid)
	ZEN_END_REFLECT(CastProbeDerived)

	ZEN_BEGIN_REFLECT(CastProbeSibling)
		ZEN_REFLECT_SUPER(CastProbeBase)
	ZEN_END_REFLECT(CastProbeSibling)

	TEST(ReflectionCastTest, IsChildOfIsReflexiveAndDirectional)
	{
		const zen::TypeInfo& base{ CastProbeBase::StaticTypeInfo() };
		const zen::TypeInfo& derived{ CastProbeDerived::StaticTypeInfo() };

		EXPECT_TRUE(base.IsChildOf(base));      // 反射的(UE の UClass::IsChildOf と同じ)
		EXPECT_TRUE(derived.IsChildOf(base));   // 孫→祖父もチェーンで真
		EXPECT_FALSE(base.IsChildOf(derived));  // 逆方向は偽
		EXPECT_FALSE(CastProbeSibling::StaticTypeInfo().IsChildOf(derived)); // 兄弟は偽
	}

	TEST(ReflectionCastTest, GetTypeInfoReturnsDynamicType)
	{
		CastProbeDerived derived{};
		CastProbeBase* asBase{ &derived };
		// 基底ポインタ経由でも実型(派生の BODY 展開が override)。
		EXPECT_EQ(&asBase->GetTypeInfo(), &CastProbeDerived::StaticTypeInfo());
	}

	TEST(ReflectionCastTest, InstanceIsA)
	{
		CastProbeDerived derived{};
		CastProbeBase* asBase{ &derived };
		EXPECT_TRUE(asBase->IsA<CastProbeBase>());
		EXPECT_TRUE(asBase->IsA<CastProbeMid>());
		EXPECT_TRUE(asBase->IsA<CastProbeDerived>());
		EXPECT_FALSE(asBase->IsA<CastProbeSibling>());
	}

	TEST(ReflectionCastTest, CastDownAcrossHierarchy)
	{
		CastProbeDerived derived{};
		CastProbeBase* asBase{ &derived };

		EXPECT_EQ(zen::Cast<CastProbeMid>(asBase), &derived);      // 中間へダウンキャスト
		EXPECT_EQ(zen::Cast<CastProbeDerived>(asBase), &derived);  // 実型へダウンキャスト
		EXPECT_EQ(zen::Cast<CastProbeSibling>(asBase), nullptr);   // 無関係な型は nullptr
	}

	TEST(ReflectionCastTest, CastFailsForBaseInstance)
	{
		CastProbeBase base{};
		EXPECT_EQ(zen::Cast<CastProbeDerived>(&base), nullptr); // 実体が基底なら派生へは失敗
		EXPECT_EQ(zen::Cast<CastProbeBase>(&base), &base);      // 同型は成功(反射的)
	}

	TEST(ReflectionCastTest, CastUpAndConstAndNull)
	{
		CastProbeDerived derived{};
		CastProbeMid* asMid{ &derived };
		EXPECT_EQ(zen::Cast<CastProbeBase>(asMid), &derived); // アップキャストも同式で成立

		const CastProbeBase* constBase{ &derived };
		EXPECT_EQ(zen::Cast<CastProbeDerived>(constBase), &derived); // const 版

		CastProbeBase* null{ nullptr };
		EXPECT_EQ(zen::Cast<CastProbeDerived>(null), nullptr); // nullptr は nullptr
	}
}
