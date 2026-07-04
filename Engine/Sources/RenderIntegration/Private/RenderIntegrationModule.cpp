#include <ZnCore/Memory/Memory.h>

// RenderIntegration モジュールの translation unit。DLL ビルド時の global operator new/delete を
// zen::Memory(単一共有ヒープ)へ集約する規約([[module-memory-overrides]])。
#if defined(ZEN_RENDERINTEGRATION_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif
