// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Components/MeshComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/SpatialComponent.h>

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(MeshComponent)
	ZEN_REFLECT_SUPER(SpatialComponent)
ZEN_END_REFLECT(MeshComponent)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(StaticMeshComponent)
	ZEN_REFLECT_SUPER(MeshComponent)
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
	ZEN_REFLECT_FIELD(_location)
	ZEN_REFLECT_FIELD(_rotation)
	ZEN_REFLECT_FIELD(_scale)
ZEN_END_REFLECT(SpatialComponent)
}
