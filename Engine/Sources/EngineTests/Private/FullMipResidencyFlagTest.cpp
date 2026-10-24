// 参照の使われ方の宣言(Docs/Design/VideoMemoryBudget.md §8.2 段階 4): ZNPROPERTY(FullMipResidency) はリフレクションの
// フィールドフラグとして届く(cook が ImportMap 行へ、ライブ World の参照代入が ResourceManager へ宣言する元)。
#include <gtest/gtest.h>

#include <ZnEngine/Components/FoliageScatterComponent.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>

TEST(FullMipResidencyFlag, FoliageDensityMapDeclaresFullMipResidency)
{
	const zen::TypeInfo& type{ zen::FoliageScatterComponent::StaticTypeInfo() };
	uint32_t flagged{ 0 };
	for (const zen::ReflectedField& field : type.GetFields())
	{
		if (field.IsFullMipResidency())
		{
			++flagged;
			EXPECT_EQ(field.type.kind, zen::ReflectedKind::ResourceRef);
			EXPECT_EQ(field.type.resourceTypeId, zen::ResTexture::kTypeId) << "密度マップ以外に付いている";
		}
	}
	EXPECT_EQ(flagged, 1u) << "密度マップ(_densityMap)に FullMipResidency が付いていない";
}
