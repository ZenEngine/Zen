#include <ZnCore/Memory/Memory.h>

// Renderer モジュールの translation unit。
// 現状は Renderer を DLL ビルドするときの global operator new/delete オーバーライドのみ
// (この DLL の確保をエンジンアロケータ zen::Memory=Core.dll 実体へ集約。詳細は Core/Private/CoreModule.cpp)。
// 将来 IMPLEMENT_MODULE 等モジュール単位のコードもここに置く。
#if defined(ZEN_RENDERER_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(Renderer)
