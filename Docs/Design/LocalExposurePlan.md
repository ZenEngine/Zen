# Zen ローカル露出の実装計画

Claude Code 向けの引き継ぎ。2026年10月5日のコード確認に基づく提案。実装済み仕様ではない。着手時に最新コードを再確認し、実装・検証できた段階だけを完了として記録する。

目的は、明るい屋外と暗い室内が同時に映る画面で、全体の露出や色調を崩さず、両方の情報を読み取りやすくすること。既存の自動露出と ACES／GT／UCS のトーンマップを維持し、その間に局所的な EV 補正を追加する。方式は log 輝度の bilateral base/detail 分離を第一候補とする。

関連計画: [RT リフレクション](RayTracedReflectionsPlan.md)。両機能は別々に On/Off・検証できるようにする。RT の画質評価は、まず本機能を無効・固定露出にして行う。

## 実装方針と範囲

- 最初の実装範囲は L0〜L3。L4 は条件付きの後続作業。
- 自動露出の測光・適応とローカル露出は別の機能。局所補正を自動露出のヒストグラムへ戻さない。
- Bloom の方式・強度・測光順序やトーンカーブの変更を同時に行わない。差が出ても、ローカル露出が必要だった証拠と既存の不具合の証拠を混同しない。
- 初期は強度 0 を既定値とし、既存の見た目を維持する。推奨設定はテストシーン用プリセットとして保存する。
- 実装は Slang と既存 RenderGraph／PostProcess の登録経路を使用する。手書きの専用エディタ UI は作らない。
- Ghost of Tsushima の公開講演は方式の参考、UE の公開ドキュメントは操作項目の参考とする。UE・Unity・GPL のソースは参照・引用しない。

## 確認済みの現状と着手箇所

| 対象 | 確認した挙動と入口 |
|---|---|
| 全体露出 | `Engine/Sources/Renderer/Private/Pipeline/Nodes/ExposureNode.cpp`。AfterPostProcess の内部解像度 SceneColor を測光。Manual と Auto を ExposureProduct にまとめる |
| ポスト順序 | `Engine/Sources/Renderer/Private/Pipeline/Nodes/PostProcessNode.cpp`。TAA 後・Bloom 前の色を SSR 履歴へ保存し、その後 DOF／MotionBlur／Bloom。現在の測光は Bloom 合成後 |
| 露出適用 | `Engine/Shaders/Private/ZnShaders/PostProcess/Tonemap.slang` の `LoadExposedScene`。HDR に全体露出を掛けてから SDR／HDR のトーンマップへ渡す |
| 単位 | `Engine/Sources/Renderer/Public/ZnRenderer/LightUnits.h`、`PostProcess/ExposureParams.h`、`Private/Post/AutoExposurePass.cpp`。固定プリ露出と物理 EV100 の変換がある |
| 設定経路 | `Docs/Design/PostProcessRegistry.md`、`PostProcessVolume.md`。Params／Effect／登録／Snapshot／解決済み値の既存経路に追加する |
| パイプライン統合 | `Engine/Sources/Renderer/Private/Pipeline/Nodes/TonemapNode.cpp`、`Private/Post/TonemapPass.cpp`。実際の入出力と解像度を再確認する |

着手時に `AGENTS.md`、対象ディレクトリの追加指示、`RenderPipeline.md`、`RenderCheck.md` を読む。未コミット変更が多数あるため、既存差分を退避・上書き・巻き戻ししない。エディタ／ランタイムを外部操作するときは先に `.claude/skills/zen-operations/SKILL.md` を読む。

## L0 基準画像と物理量の契約

同じカメラ・照明・トーンマッパーで、Manual 固定露出と Auto の両方を撮影できる状態を作る。最初は Bloom／DOF／MotionBlur 無効で局所補正を検証し、その後個別に戻す。

次の契約を短い設計節として実装前に確定する。

1. SceneColor は既存の固定プリ露出を含む線形 HDR。局所倍率は無次元で、プリ露出や全体露出を二重に掛けない。
2. base/detail 分離はトーンマップ前の log2 輝度で行う。輝度係数は現行色空間の正典を使い、epsilon・無効値の扱いを定義する。
3. 自動露出は局所補正前の入力を維持する。UI・デバッグオーバーレイを局所統計に含めない。
4. SSR 色履歴・反射プローブ・GI・RT の照明入力には局所補正後の色を入れない。表示依存の補正を物理照明へ戻さない。
5. 診断ビューとアセットプレビューで適用する条件を明文化する。少なくとも生の HDR／照明診断は補正なしで読めること。

検証画像は窓のある暗室、逆光の人物、薄い柱と空、暗所の小さな発光面、均一グレー、色票を用意する。画面端まで動くカメラ経路も保存する。

完了条件: 補正前 HDR、全体露出 EV、表示画像、カメラ・設定・ビルド情報が一組で再現できる。

## L1 最小の局所補正を成立させる

### 提案する数式

以下は Zen 向けの初期案であり、他製品と同一の数式を主張するものではない。

- `l = log2(max(Y, epsilon))`：SceneColor の輝度。
- `B_edge`：空間と log 輝度の近さで重み付けした base。
- `B_soft`：同じ log 輝度を広い空間フィルタで平滑化した base。
- `B = lerp(B_edge, B_soft, softMix)`、`D = l - B`。
- `p`：局所補正前の画面から求める log 輝度の基準値。初期は有効画素の平均を候補にし、全黒時の規約を定義する。既存ヒストグラムの出力と同一だと仮定しない。
- `c(B)`：`B < p` で shadowContrast、その他で highlightContrast。1 が補正なし、0〜1 が圧縮。ピボット付近の滑らかな接続を確認する。
- `lTarget = p + c(B) * (B - p) + detailScale * D`。
- `deltaEV = strength * clamp(lTarget - l, -maxDarkenEV, maxBrightenEV)`。
- トーンマップ入力を `SceneColor.rgb * globalExposure * exp2(deltaEV)` とする。

初期 detailScale は 1。色の比を保つ単一倍率を RGB に掛ける。チャンネル別の局所補正はしない。強度 0 ではパス自体を積まない。両 contrast と detailScale が 1 なら中立になることをテストする。

均一画像では `B = p = l` となり、全体の明るさをローカル露出だけで勝手に変えない設計とする。露出補正の演出は既存 ExposureParams に任せる。一定倍率を掛けた HDR と、それを打ち消す全体露出で局所補正が不変になるかも確認する。

### 空間フィルタ

最初に小さな画像用の直接 bilateral 評価を品質基準として用意する。製品経路は bilateral grid の構築・平滑化・slice と広域 log 輝度 blur を候補とする。グリッド寸法、輝度軸範囲、空セル、重み正規化、境界処理、splat の競合処理を設計する。float atomic の特定ハード依存を無条件に持ち込まない。

低解像度化は log 輝度をどう集約するかで結果が変わる。輝度の平均を取ってから log にする処理と、log の平均を同一視しない。L0 で選んだ統計を基準実装と製品経路でそろえる。

Ghost のグリッド寸法や blend 比を固定の最適値としてコピーしない。まず解像度に対するフィルタ半径を定義し、1920×1080 を基準に薄い輪郭のハローと低周波の明暗を確認する。

完了条件: 強度ゼロ・中立パラメータの一致、均一画像の不変性、全黒と高輝度での有限性が GPU テストで通り、窓のある暗室で補正の方向が期待どおりになる。

## L2 パイプラインと設定へ統合

- 提案する新規型は `LocalExposureParams` と対応する Effect。既存登録・保存・Volume blend・カメラ override に乗せる。ファイル名は機能名にし、参考製品名を使わない。
- 操作項目は strength、shadowContrast、highlightContrast、maxBrightenEV、maxDarkenEV、softMix を優先。detailScale は最初 1 固定でもよい。品質パラメータと演出パラメータを混同しない。
- 範囲検証は UI メタデータだけに頼らず、読み込み・解決後にも有限値と範囲を保証する。補間後に不正値が出ないことを確認する。
- 初期の生成位置は、現在の測光と同じ内部解像度・Bloom 合成後・局所補正前の SceneColor とする。全体露出の測光入力は変えない。
- 局所 EV マップを専用のパイプライン product として運び、最終倍率は Tonemap の共通 HDR ロードで一度だけ掛ける。SDR／HDR と各トーンマッパーの経路をそろえる。
- 内部解像度と表示解像度の UV、jitter、画像端を定義する。拡大時は log 輝度をガイドにした slice／復元を検討し、単純な補間で空と柱の境界を壊さない。
- 設定・記述子・PSO は既存 cook／ビルド経路で準備する。無効時に無効 SRV を参照しない。
- GPU デバッグ表示として base、detail、deltaEV、clamp された画素を用意する。

完了条件: 既存シーンの無効時画像が一致し、Volume 保存・読み戻し・重なり・カメラ override が機能する。局所補正の On/Off で自動露出の状態値が変わらないことを同一入力で検証する。

## L3 動画品質と性能を確定する

最初は局所 EV マップに新しい時間履歴を持たせず、既存 TAA 後の入力で評価する。動きでちらつく場合だけ、原因を特定して履歴を追加する。履歴を追加するなら速度ベクトル、遮蔽解除、カメラカット、ビュー別状態、リサイズ、露出単位変更の扱いまで実装する。固定 0.9 blend だけで安定したことにしない。

| 検証 | 合格判断 |
|---|---|
| グレー／色票／露出倍率変更 | 中立性、単位の整合、補正前 RGB 比の保持。表示変換で生じる色変化とは分ける |
| 窓・薄い柱・葉と空 | 輪郭に明暗の帯を新設しない。細部の見やすさと大域コントラストを比較 |
| 暗所の発光材と Bloom | ハロー、光のにじみの抑え過ぎ、暗部ノイズの過増幅を確認 |
| カメラ移動・カット・点灯消灯 | 局所的なちらつき、露出ポンピング、履歴残留を連続フレームで確認 |
| Auto／Manual、SDR／HDR、解像度変更 | 同じ物理量を扱い、古い状態が混入しない |

数値テストの許容誤差は対象フォーマットと基準計算から決め、実装結果を正解値にしない。全体 RMSE だけで局所的なハローを見逃さず、輪郭 ROI と時間方向も比較する。

対象は会話上の RTX 3070・1920×1080。着手時に実機・ドライバー・内部解像度を記録して確認する。所要 ms は未計測であり、AAA 共通の合格値はない。グリッド生成・blur・復元・最終適用の差分、GPU フレーム時間、メモリ、median／p95 を記録し、品質別の比較表を出す。

## L4 後続候補

Fusion 系、照度ベースの全体測光、動的プリ露出への変更は初期完了条件に含めない。bilateral 系で残る問題と実測負荷を示してから別計画にする。入力の FP16 保存時点で失われた暗部情報を、ローカル露出で復元できるとは主張しない。

## 検証と引き渡し

- 開発中は関連する数値／GPU テストを絞って実行する。無関係な全テストや全撮影を編集ごとに繰り返さない。
- `.cpp`／`.h`／`.slang` 追加時は Sharpmake 再生成。関係するビルドとテストを通し、描画変更時の `./Verify.ps1 -SkipTests -RenderChecks` を実行する。GPU／cooked 不足は明記する。
- 同一レベル内の連続撮影は既存の正式なバッチ経路がある場合に利用する。各比較で設定と必要な履歴をリセットし、コールド起動・初期化の検証は別に残す。
- 性能だけを計るテストは `DISABLED_`。RenderCheck のしきい値／allowedWarnings を緩めない。Golden 更新は差分画像とユーザー承認が必要。
- 実装に合わせ `RenderPipeline.md`、PostProcess 関連設計書と本書の状態を更新する。コミットは依頼がある場合だけ。
- 引き渡しは比較画像・短い連続フレーム・設定・実行コマンド・ビルド識別・テスト結果・性能表・未対応事項。見た目だけで「AAA 品質」と断定しない。

## 公開参考資料

- [Real Time Samurai Cinema](https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html)：log 輝度の base/detail と局所コントラスト処理の参考。照度ベースの全体測光は本計画と分離する。
- [UE Auto Exposure 公開ドキュメント](https://dev.epicgames.com/documentation/en-us/unreal-engine/auto-exposure-in-unreal-engine)：Local Exposure の操作項目と方式の説明のみ参照。ソースは参照しない。

上記資料は設計上の参考であり、本書の初期数式や品質基準が他製品と同一であることを意味しない。許諾ある外部コードを使う場合は、ライセンスを確認し、AGENTS.md の第三者コード表示と `.tps` を適用する。
