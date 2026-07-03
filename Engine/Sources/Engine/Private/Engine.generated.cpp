// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/SpatialComponent.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(DirectionalLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
ZEN_END_REFLECT(DirectionalLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(LightComponent)
	ZEN_REFLECT_SUPER(SpatialComponent)
	ZEN_REFLECT_FIELD(_color)
	ZEN_REFLECT_FIELD(_intensity)
ZEN_END_REFLECT(LightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MeshComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
ZEN_END_REFLECT(MeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PointLightComponent)
	ZEN_REFLECT_SUPER(LightComponent)
	ZEN_REFLECT_FIELD(_attenuationRadius)
ZEN_END_REFLECT(PointLightComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(StaticMeshComponent)
	ZEN_REFLECT_SUPER(MeshComponent)
	ZEN_REFLECT_FIELD(_mesh)
ZEN_END_REFLECT(StaticMeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EntityComponent)
ZEN_END_REFLECT(EntityComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SpatialComponent)
	ZEN_REFLECT_SUPER(EntityComponent)
	ZEN_REFLECT_FIELD(_translation)
	ZEN_REFLECT_FIELD(_rotation)
	ZEN_REFLECT_FIELD(_scale)
ZEN_END_REFLECT(SpatialComponent)
}
