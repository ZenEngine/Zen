// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnNavigationIntegration/NavigationComponents.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(NavMeshBoundsComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Navigation/Nav Mesh Bounds")
	ZEN_REFLECT_FIELD(_halfExtents)
	ZEN_REFLECT_FIELD_SETTER(_halfExtents, SetHalfExtents)
ZEN_END_REFLECT(NavMeshBoundsComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(NavModifierComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Navigation/Nav Modifier")
	ZEN_REFLECT_FIELD(_ignoreFromBuild)
	ZEN_REFLECT_FIELD_SETTER(_ignoreFromBuild, SetIgnoreFromBuild)
	ZEN_REFLECT_FIELD(_area)
	ZEN_REFLECT_FIELD_SETTER(_area, SetArea)
ZEN_END_REFLECT(NavModifierComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(NavLinkComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Navigation/Nav Link")
	ZEN_REFLECT_FIELD(_startOffset)
	ZEN_REFLECT_FIELD_SETTER(_startOffset, SetStartOffset)
	ZEN_REFLECT_FIELD(_endOffset)
	ZEN_REFLECT_FIELD_SETTER(_endOffset, SetEndOffset)
	ZEN_REFLECT_FIELD(_radius)
	ZEN_REFLECT_FIELD_SETTER(_radius, SetRadius)
	ZEN_REFLECT_FIELD(_bidirectional)
	ZEN_REFLECT_FIELD_SETTER(_bidirectional, SetBidirectional)
ZEN_END_REFLECT(NavLinkComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(NavObstacleComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_REQUIRE(TransformComponent)
	ZEN_REFLECT_DISALLOW_MULTIPLE()
	ZEN_REFLECT_ADD_COMPONENT_MENU(u8"Navigation/Nav Obstacle")
	ZEN_REFLECT_FIELD(_halfExtents)
	ZEN_REFLECT_FIELD_SETTER(_halfExtents, SetHalfExtents)
ZEN_END_REFLECT(NavObstacleComponent)
}
