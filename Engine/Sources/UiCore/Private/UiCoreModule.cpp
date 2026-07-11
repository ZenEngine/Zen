#include <ZnCore/Memory/Memory.h>

// UiCore モジュールの translation unit。
// UiCore を DLL ビルドするときの global operator new/delete オーバーライド
// (この DLL の確保をエンジンアロケータ zen::Memory へ集約)。
#if defined(ZEN_UICORE_EXPORTS)
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()
#endif
