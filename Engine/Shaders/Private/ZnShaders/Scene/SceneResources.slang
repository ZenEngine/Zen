module "ZnShaders.Scene.SceneResources";

static const uint ZEN_INVALID_SHADER_RESOURCE_INDEX = 0xFFFFFFFF;
static const uint ZEN_INVALID_DRAW_INDEX = 0xFFFFFFFF;
static const uint ZEN_INVALID_MATERIAL_INDEX = 0xFFFFFFFF;

// C++: SceneResourcePushConstants
// Root constants b0 layout:
//   dword 0: drawDataBufferIndex
//   dword 1: materialDataBufferIndex
//   dword 2: drawIndex
cbuffer ZenScenePushConstants : register(b0)
{
	uint gDrawDataBufferIndex;
	uint gMaterialDataBufferIndex;
	uint gDrawIndex;
};

struct ZenGpuSceneDrawData
{
	float4x4 localToWorld;
	float4x4 previousLocalToWorld;
	uint materialIndex;
	uint meshIndex;
	uint objectIndex;
	uint sectionIndex;
};

struct ZenGpuSceneMaterialData
{
	uint parameterDataBufferIndex;
	uint parameterDataOffsetInBytes;
	uint textureTableIndex;
	uint samplerTableIndex;
};

ByteAddressBuffer ZenGetDrawDataBuffer()
{
	DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gDrawDataBufferIndex;
	return handle;
}

ByteAddressBuffer ZenGetMaterialDataBuffer()
{
	DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gMaterialDataBufferIndex;
	return handle;
}
