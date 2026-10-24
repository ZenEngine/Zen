// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnTextureCook/TextureProduct.h>

static_assert(sizeof(::zen::TextureProduct) == 32, "product layout drift: TextureProduct");
static_assert(alignof(::zen::TextureProduct) == 4, "product layout drift: TextureProduct");
static_assert(offsetof(::zen::TextureProduct, width) == 0, "product layout drift: TextureProduct.width");
static_assert(offsetof(::zen::TextureProduct, height) == 4, "product layout drift: TextureProduct.height");
static_assert(offsetof(::zen::TextureProduct, mipCount) == 8, "product layout drift: TextureProduct.mipCount");
static_assert(offsetof(::zen::TextureProduct, format) == 12, "product layout drift: TextureProduct.format");
static_assert(offsetof(::zen::TextureProduct, srgb) == 16, "product layout drift: TextureProduct.srgb");
static_assert(offsetof(::zen::TextureProduct, pixelChunk) == 20, "product layout drift: TextureProduct.pixelChunk");
static_assert(offsetof(::zen::TextureProduct, addressMode) == 24, "product layout drift: TextureProduct.addressMode");
static_assert(offsetof(::zen::TextureProduct, mipChunkCount) == 28, "product layout drift: TextureProduct.mipChunkCount");

static_assert(sizeof(::zen::TextureCubeProduct) == 16, "product layout drift: TextureCubeProduct");
static_assert(alignof(::zen::TextureCubeProduct) == 4, "product layout drift: TextureCubeProduct");
static_assert(offsetof(::zen::TextureCubeProduct, faceSize) == 0, "product layout drift: TextureCubeProduct.faceSize");
static_assert(offsetof(::zen::TextureCubeProduct, mipCount) == 4, "product layout drift: TextureCubeProduct.mipCount");
static_assert(offsetof(::zen::TextureCubeProduct, format) == 8, "product layout drift: TextureCubeProduct.format");
static_assert(offsetof(::zen::TextureCubeProduct, pixelChunk) == 12, "product layout drift: TextureCubeProduct.pixelChunk");
