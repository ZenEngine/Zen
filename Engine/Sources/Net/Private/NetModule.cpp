#include <ZnCore/Memory/Memory.h>

// Debug(DLL)構成で cross-module の new/delete を Core のエンジンアロケータへ集約する(全 DLL 必須。
// 未定義だと DLL 境界を越えた STL 解放で _CrtIsValidHeapPointer アサートになる)。
#if defined(ZEN_NET_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(Net)
