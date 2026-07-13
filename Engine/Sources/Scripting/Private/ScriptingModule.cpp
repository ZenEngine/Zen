#include <ZnCore/Memory/Memory.h>

// Debug(DLL)構成で cross-module の new/delete を Core のエンジンアロケータへ集約する(全 DLL 必須)。
#if defined(ZEN_SCRIPTING_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(Scripting)
