#pragma once
#include <ZnXessUpscaler/XessUpscalerApi.h>
#include <cstdint>

namespace zen
{
	class RenderPipeline;

	/**
	* Intel XeSS 超解像プラグイン(モジュール "XessUpscaler")。
	*
	* 構成:
	*  - RenderPipeline の外部テンポラルアップスケーラ(ITemporalUpscaler。ポストプロセスの後・Main 分岐): 内部解像度の
	*    HDR + 深度 + velocity を xessD3D12Execute で出力解像度へ再構成する。ジッタ系列と品質段階からの内部解像度比も決める。
	*    r.XeSS が有効なパイプラインでは標準 TAA の代わりにこれが走る。
	*  - CVar: r.XeSS(0=Off 1=On。既定 Off。On で r.AA を 3=External にする)/ r.XeSS.Quality(品質段階)。
	*
	* ModuleManager::LoadModule(u8"XessUpscaler") で StartupModule が登録し、Unload で外す。
	* テスト等で明示登録したいときは RegisterXessUpscaler / UnregisterXessUpscaler。
	*/

	/** 外部アップスケーラとして登録する(冪等)。false = XeSS SDK 無しのビルド、または別のアップスケーラが登録済み。 */
	ZNXESSUPSCALER_API bool RegisterXessUpscaler();
	/** 登録を外す(未登録は no-op)。 */
	ZNXESSUPSCALER_API void UnregisterXessUpscaler();

	/** XeSS SDK(libxess.dll)のバージョン(超解像ライブラリ番号。SDK 3.0.2 同梱 = 2.0.2)。 */
	struct XessSdkVersion final
	{
		uint32_t major{ 0 };
		uint32_t minor{ 0 };
		uint32_t patch{ 0 };
	};
	/** SDK がリンクされているか(ZEN_WITH_XESS)。 */
	[[nodiscard]] ZNXESSUPSCALER_API bool IsXessSdkAvailable() noexcept;
	/** SDK のバージョンを問い合わせる。SDK 無しのビルドでは false。 */
	[[nodiscard]] ZNXESSUPSCALER_API bool QueryXessSdkVersion(XessSdkVersion& outVersion) noexcept;

	/** 診断: このパイプラインの XeSS が直近の Render で xessD3D12Execute を積んだか(実体なし/スキップは false)。 */
	[[nodiscard]] ZNXESSUPSCALER_API bool DidXessUpscaleLastRender(const RenderPipeline& pipeline) noexcept;
	/**
	* 診断: 直近の Render で XeSS の履歴をリセットしたか(初回 / view 切替 / リサイズ / フレーム飛び / 履歴世代の変化 =
	* ViewportContext::InvalidateTemporalHistory)。プラグイン固有の状態がエンジン共通の無効化通知に従うことの検証用。
	*/
	[[nodiscard]] ZNXESSUPSCALER_API bool DidXessResetHistoryLastRender(const RenderPipeline& pipeline) noexcept;
}
