#pragma once
// Zen-Fbx2AssetHost.dll の C ABI。FBX(ufbx)→ geometry artifact(ZMGI)+ skeleton/clip artifact + scene.json。
// エディタ(C#)は FbxMeshImporter.cs から P/Invoke し、CLI(Zen-Fbx2Asset.exe)は薄いラッパとして同じ関数を呼ぶ。
//
// スレッド契約: ZenImportFbx は**再入可能**で、別ファイルなら複数スレッドから同時に呼べる
// (ufbx はシーンごとに独立。本 DLL は呼び出しごとの状態しか持たず、ログ出力先はスレッドローカル)。
// 同じ出力ディレクトリへ同時に書くのは呼び出し側の責任で避けること。
#include <stdint.h>

#if defined(ZEN_FBX2ASSETHOST_EXPORTS)
	#define ZEN_FBX2ASSETHOST_API __declspec(dllexport)
#elif defined(_WIN32)
	#define ZEN_FBX2ASSETHOST_API __declspec(dllimport)
#else
	#define ZEN_FBX2ASSETHOST_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif

	/** ログ行の受け口。level: 0=info / 1=warn / 2=error。line は UTF-8・改行なし。呼び出しスレッド = 変換スレッド。 */
	typedef void (*ZenFbxLogFn)(void* user, int level, const char* line);

	/** 変換オプション(未指定 = 既定)。将来の追加は末尾へ(size で互換判定)。 */
	typedef struct ZenFbxImportOptions
	{
		uint32_t size;                // sizeof(ZenFbxImportOptions)
		double metersPerUnitOverride; // 0 = FBX の SystemUnit から自動。>0 で上書き(1 = 変換なし)
		char upAxisOverride;          // 0 = 宣言どおり / 'y' / 'z' = 宣言を上書き
	} ZenFbxImportOptions;

	/**
	* FBX を変換する。
	*  - outputPath がディレクトリ: ノード分割(既定)。<dir>/geometry/NNNN.bin + skeleton.zska + *_clip.zana + scene.json
	*  - outputPath が ".znasset": 互換モード(全ノードを 1 メッシュへ統合して書く)
	* 戻り値 = 旧 exe と同じ終了コード: 0 成功 / 2 ロード失敗 / 3 書き出し失敗(1 つも書けない含む)/ 4 オプション不正 / 5 統合メッシュ検証失敗。
	* log は null 可(その場合 stdout/stderr へ出す)。
	*/
	ZEN_FBX2ASSETHOST_API int ZenImportFbx(
		const char* inputPath, const char* outputPath, const ZenFbxImportOptions* options,
		ZenFbxLogFn log, void* logUser);

	/** FBX 無しの znasset 書き出し/読み戻し自己テスト(三角形)。0 = 成功。 */
	ZEN_FBX2ASSETHOST_API int ZenRunFbxSelfTest(const char* outputPath, ZenFbxLogFn log, void* logUser);

	/** スキン経路の自己テスト(埋め込み ASCII FBX)。0 = 成功。 */
	ZEN_FBX2ASSETHOST_API int ZenRunFbxSkinSelfTest(const char* outputDir, ZenFbxLogFn log, void* logUser);

#ifdef __cplusplus
}
#endif
