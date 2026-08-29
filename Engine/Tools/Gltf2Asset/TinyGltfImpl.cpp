// tinygltf v3 / stb の実装展開はこの TU の 1 回だけ。
// v3 の実装体は tiny_gltf_v3.c(C だが C++ として妥当 — 公式の header-only ルートも
// TINYGLTF3_IMPLEMENTATION で同じ .c を C++ TU へ include する)。ここでは .c を直接 include し、
// unity(blob)ビルドで他 TU が先にヘッダを include していても実装が必ずこの TU に入るようにする
// (ヘッダ側の TINYGLTF3_IMPLEMENTATION 分岐は include ガード内=blob の並び順に依存するため使わない)。
// stb は実装部が include ガードの外にあるため、展開後 #undef して並び順非依存にする。
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#define TINYGLTF3_ENABLE_FS // 既定 fopen 経由で外部 .bin/URI を読む(ローカル import ツール用途)
#include <tiny_gltf_v3.c>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>
#undef STB_IMAGE_IMPLEMENTATION
#undef STB_IMAGE_WRITE_IMPLEMENTATION
ZEN_THIRD_PARTY_INCLUDES_END
