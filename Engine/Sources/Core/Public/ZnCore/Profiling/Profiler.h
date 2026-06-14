#pragma once

/**
* CPUプロファイリングの抽象化レイヤ。
*
* 方針(検討結果):
* - **バックエンドは Tracy を採用**。理由: クロスプラットフォーム、フレーム/ゾーン/ロック/アロケーションの
*   タイムライン、サンプリング、低オーバーヘッド、無料。PIXはGPUキャプチャに強くツール/OS依存なので
*   GPU用([[pix-gpu-capture]])に温存し、CPUゾーンはTracyに寄せる。将来PIXのCPUイベント
*   (PIXScopedEvent)へ差し替えられるよう、利用側は下のZEN_PROFILE_*マクロだけを使う。
* - **既定は無効(no-op)**。`ZEN_PROFILE_ENABLED=1` かつ `ZEN_PROFILE_BACKEND_TRACY` を定義すると有効化。
*   無効時はマクロが全て消えるので、計装を撒いてもリリースに影響しない。
*
* 有効化手順(ビルド側):
*   1. プロファイルしたい構成で `ZEN_PROFILE_ENABLED=1` と `ZEN_PROFILE_BACKEND_TRACY` を Defines に追加。
*   2. Thirdparty の Tracy(public/ を include、public/TracyClient.cpp を TRACY_ENABLE 付きでコンパイル)へ依存させる。
*   3. アプリ起動側で接続を待つ(Tracyプロファイラを起動して Connect)。
*
* 使い方(利用側):
*   void Foo() {
*       ZEN_PROFILE_ZONE();              // 関数名で1ゾーン
*       ZEN_PROFILE_ZONE_NAMED("Phase"); // 明示名
*   }
*   ループ末尾で ZEN_PROFILE_FRAME_MARK();
*/

#ifndef ZEN_PROFILE_ENABLED
#define ZEN_PROFILE_ENABLED 0
#endif

#if ZEN_PROFILE_ENABLED && defined(ZEN_PROFILE_BACKEND_TRACY)

#include <tracy/Tracy.hpp>

/** フレーム境界マーク(メインループ末尾で1回)。 */
#define ZEN_PROFILE_FRAME_MARK()             FrameMark
/** 名前付きフレーム(複数フレームストリーム用)。 */
#define ZEN_PROFILE_FRAME_MARK_NAMED(name)   FrameMarkNamed(name)
/** スコープゾーン(関数名)。RAIIで自動終了。 */
#define ZEN_PROFILE_ZONE()                   ZoneScoped
/** スコープゾーン(明示名・コンパイル時文字列)。 */
#define ZEN_PROFILE_ZONE_NAMED(name)         ZoneScopedN(name)
/** スコープゾーン(明示名 + 色)。 */
#define ZEN_PROFILE_ZONE_COLOR(name, color)  ZoneScopedNC(name, color)
/** 現在ゾーンへ動的テキストを付与。 */
#define ZEN_PROFILE_ZONE_TEXT(text, size)    ZoneText(text, size)
/** 直前の ZEN_PROFILE_ZONE() に実行時の名前を付ける(コンパイル時文字列でない名前用。例: パス名)。 */
#define ZEN_PROFILE_ZONE_NAME(text, size)    ZoneName(text, size)
/** スレッド名を設定(各ワーカ起動時に1回)。 */
#define ZEN_PROFILE_THREAD_NAME(name)        tracy::SetThreadName(name)
/** 数値の時系列プロット。 */
#define ZEN_PROFILE_PLOT(name, value)        TracyPlot(name, value)
/** メッセージをタイムラインへ。 */
#define ZEN_PROFILE_MESSAGE(text, size)      TracyMessage(text, size)

#else // 無効(no-op)。マクロは全て消える。

#define ZEN_PROFILE_FRAME_MARK()             ((void)0)
#define ZEN_PROFILE_FRAME_MARK_NAMED(name)   ((void)0)
#define ZEN_PROFILE_ZONE()                   ((void)0)
#define ZEN_PROFILE_ZONE_NAMED(name)         ((void)0)
#define ZEN_PROFILE_ZONE_COLOR(name, color)  ((void)0)
#define ZEN_PROFILE_ZONE_TEXT(text, size)    ((void)0)
#define ZEN_PROFILE_ZONE_NAME(text, size)    ((void)0)
#define ZEN_PROFILE_THREAD_NAME(name)        ((void)0)
#define ZEN_PROFILE_PLOT(name, value)        ((void)0)
#define ZEN_PROFILE_MESSAGE(text, size)      ((void)0)

#endif
