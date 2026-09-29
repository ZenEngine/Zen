#pragma once
// Zen-TerrainCookHost.dll の C ABI。
//  - ZenCookTerrain: エディタの TerrainAsset(.znasset)を読み、runtime 用 cooked TerrainProduct を書く(旧 Zen-TerrainCooker.exe の本体)。
//  - ZenTerrainLiveDiff: 同じ合成コードで「生成物レイヤー(スプライン/パッチ)だけが違う 2 つのソース」を合成し、
//    高さが変わったセクタの差(新 − 旧。float32 257²・m)と、Road/Water 距離場の新しい全体場(u8)+ 変わった矩形を返す。
//    エディタはこれをランタイムの編集セッション(TerrainEditBaseAdjustMsg)/ WorldData 上書き(TerrainWorldDataUploadMsg)で
//    表示へ写す = 全体 cook なしで生成物の変更を反映する(ProceduralLandscape.md §13.10・§4.3 の差分契約)。
//
// 契約:
//  - 入力は .znasset のパス(エディタは保存と同じ ZNAS を一時ファイルへ書く。cook のロジックを複製しない = 結果は保存 → 再 cook と同じ)。
//  - スレッド契約: 各関数は再入可能(呼び出しごとの状態しか持たない)。コールバックは呼び出しスレッドで同期に呼ぶ。
//  - 合成と距離場は cook とバイト一致(同じ関数・同じ演算順。/fp:precise)。
#include <stdint.h>

#if defined(ZEN_TERRAINCOOKHOST_EXPORTS)
	#define ZEN_TERRAINCOOKHOST_API __declspec(dllexport)
#elif defined(_WIN32)
	#define ZEN_TERRAINCOOKHOST_API __declspec(dllimport)
#else
	#define ZEN_TERRAINCOOKHOST_API
#endif

#ifdef __cplusplus
extern "C"
{
#endif

	/** ログ行の受け口。level: 0=info / 1=warn / 2=error。line は UTF-8・改行なし。null なら stdout/stderr へ出す。 */
	typedef void (*ZenTerrainLogFn)(void* user, int level, const char* line);

	/**
	* TerrainAsset(.znasset)を cook して cooked TerrainProduct を書く。
	* fieldsPath = Field の計画(C# TerrainFieldPlan の側入力。Docs/Design/TerrainFields.md §2)。null / 空 = Field なし(ペイント層を作らない)。
	* 戻り値 = 旧 exe と同じ終了コード: 0 成功 / 1 引数不正 / 2 入力(または計画)が読めない / 3 高さ bulk が読めない / 4 高さのデコード失敗 / 5 書き出し失敗。
	*/
	ZEN_TERRAINCOOKHOST_API int ZenCookTerrain(const char* inPath, const char* fieldsPath, const char* outPath, ZenTerrainLogFn log, void* logUser);

	/** 高さが変わったセクタ 1 つ。offsets = 257² float32(行優先・m。新 − 旧。穴は 0)。配列は呼び出し中だけ有効。 */
	typedef void (*ZenTerrainLiveSectorFn)(void* user, uint32_t sectorX, uint32_t sectorZ, const float* offsets);
	/**
	* WorldData の u8 層 1 枚の新しい全体場(width×height 行優先)と、変わった矩形 [x0,x1)×[z0,z1)(ハロ込み・場の範囲で clamp)。
	* slot = ランタイムの GPU 行スロット(Engine の TerrainWorldDataSlot: 6 = DistanceWater / 7 = DistanceRoad)。配列は呼び出し中だけ有効。
	*/
	typedef void (*ZenTerrainLiveFieldFn)(void* user, uint32_t slot, uint32_t width, uint32_t height, const uint8_t* field,
		uint32_t x0, uint32_t z0, uint32_t x1, uint32_t z1);

	/**
	* 2 つのソース(旧 = ランタイムが今表示している生成物、新 = 今の中身。それ以外は同じ)を合成して差を返す。
	* 戻り値: 0 成功 / 1 引数不正 / 2..4 入力が読めない(ZenCookTerrain と同じ) / 6 寸法・セクタ数が違う(全体 cook が要る)。
	*/
	/** ZenTerrainLiveDiff の flags: Field(GPU スロット 10..13)の差だけを返す(高さのセクタ差・距離場を返さない)。
	 * 高さのブラシ(GPU 編集セッションが表示済み)の後に、高さを参照する Field だけを追従させる用(TerrainFields.md §4)。 */
	#define ZEN_TERRAIN_LIVE_DIFF_FIELDS_ONLY 1u

	ZEN_TERRAINCOOKHOST_API int ZenTerrainLiveDiff(const char* oldPath, const char* oldFieldsPath, const char* newPath, const char* newFieldsPath, uint32_t flags,
		ZenTerrainLiveSectorFn onSector, ZenTerrainLiveFieldFn onField, ZenTerrainLogFn log, void* logUser);

	/**
	* ペイントスロット slot から始まる Field を評価する(stopRow ≥ 0 = FieldRows の添字 stopRow の行の**下**まで = ブラシのストローク中の表示用 /
	* −1 = 全部 = cook と同じ値)。出力 = 成分ごとの面(width × height u8 × 成分数)。outField が null / 容量不足なら大きさだけ返して 8。
	* 戻り値: 0 成功 / 1 引数不正 / 2..4 入力が読めない / 7 スロットが計画に無い / 8 容量不足。
	*/
	ZEN_TERRAINCOOKHOST_API int ZenTerrainEvaluateField(const char* inPath, const char* fieldsPath, int32_t slot, int32_t stopRow,
		uint8_t* outField, uint32_t outCapacity, uint32_t* outWidth, uint32_t* outHeight, uint32_t* outComponents,
		ZenTerrainLogFn log, void* logUser);

#ifdef __cplusplus
}
#endif
