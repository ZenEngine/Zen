#pragma once
#include <cstdint>

namespace zen
{
	enum class RenderPipelineValidationPolicy : uint8_t
	{
		Fail = 0,
		LastKnownGood = 1,
	};

	/**
	* view 種別ごとの**設定**(ノードが読む値)。既定 = フル(エディタ overlay 込み)。
	* 「どのノードを積むか」は <see cref="RenderPipelineRecipe"/> の責務で、ここには機能 bool を増やさない。
	* editorOverlays / enableSsr / enableLocalExposure は DefaultRenderPipelineRecipe が Recipe へ写す(Picking / Ssr / LocalExposure を外す)。
	*/
	struct RenderPipelineDesc final
	{
		/**
		* エディタ overlay(床グリッド/ギズモ/GPU ピッキング/選択アウトライン)を積むか。
		* false = ゲーム view(該当パスを生成しない。RequestPick/TryConsumePick は no-op になる)。
		*/
		bool editorOverlays{ true };

		/**
		* トランスフォームギズモを積むか(editorOverlays が true のときのみ意味を持つ)。
		* false = ギズモパスを生成しない。ギズモは **グローバルな TransformGizmo**(メインビューポートの
		* 選択)を描くため、アセットプレビュー等「編集操作をしない viewport」は false にして漏れを防ぐ。
		*/
		bool showGizmo{ true };

		/**
		* SSR(Stochastic Screen-Space Reflections)を積むか。false = パスを生成しない。
		* SSR はテンポラル(前フレーム最終 HDR + 履歴)なので、静的なアセットプレビュー等では
		* 収束アーティファクトだけが目立つ。ミス時はプローブ→スカイへフォールバックする層構造なので
		* 切っても絵は破綻しない。
		*/
		bool enableSsr{ true };

		/**
		* ローカル露出(画素ごとの EV 補正)を積むか。false = ノードを生成しない。
		* アセットプレビュー / サムネイルは false にする(アセットそのものの明暗を見る view。view の基底を強度 0 にしても
		* Volume が上から効き得るので、構成で外す)。
		*/
		bool enableLocalExposure{ true };

		/**
		* グローバルなリファレンス・パストレーサ CVar(r.PathTracer)をこの viewport にも適用するか。
		* r.PathTracer はグローバルスイッチのため、true のままだと有効化時に RT シーンが Ready な
		* 全 viewport(アセットプレビュー窓/サムネイル)まで PT 化して混線する。
		* プレビュー/サムネイルは false にする(viewport 単位の opt-out)。
		* 表示モード(バッファ可視化含む)にこの種の opt-out は無い — per-view の
		* RenderViewSettings.viewMode が唯一の真実で、そもそもグローバル系統が存在しない。
		*/
		bool applyGlobalPathTracer{ true };

		/**
		* 環境(HDR キューブ/大気散乱/雲)を背景として描くか。
		* false = 背景を落ち着いたグレー2色のチェッカーボードに置き換える。
		* IBL は SkyLight がキューブ/スカイから焼いたものがそのまま効く=映り込み・質感は落ちない。
		* サムネイル/アセットプレビューは false にして被写体のシルエットを立てる。
		*/
		bool environmentBackground{ true };

		/**
		* compile の検証エラーをどう扱うか。
		*  - Fail        : 開発時の既定。エラーを全件ログした上で ZEN_EXPECTS を落とす(構成ミスをその場で直す)。
		*                  アサート無効ビルド(出荷)では自動的に LastKnownGood と同じ振る舞いになる。
		*  - LastKnownGood: 直前に検証を通った計画があればそれを使い続け、無ければ違反ノードを外した計画で続行する。
		*/
		RenderPipelineValidationPolicy validationPolicy{ RenderPipelineValidationPolicy::Fail };
	};
}
