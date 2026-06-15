#include <ZnCore/Memory/Memory.h>

// RenderCore モジュールの translation unit。
// 現状は RenderCore を DLL ビルドするときの global operator new/delete オーバーライドのみ
// (この DLL の確保をエンジンアロケータ zen::Memory=Core.dll 実体へ集約。詳細は Core/Private/CoreModule.cpp)。
// 将来 IMPLEMENT_MODULE 等モジュール単位のコードもここに置く。
#if defined(ZEN_RENDERCORE_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif
