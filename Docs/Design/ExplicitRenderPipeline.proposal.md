# 明示的な描画接続への移行案

2026-10-06。提案・未実装・fable レビュー待ち。
現行の正本は RenderPipeline.md。本書は採用済み仕様ではない。
旧案 RenderPipelineNodeConsolidation.proposal.md のクラス統合中心の方針に代わる検討案。

## 1. 提案

標準パイプラインの描画順とデータ接続を C++ の構築関数に明示する。
各描画機能は型付き入力を受け取り、既存 RenderGraph に処理を追加し、型付き出力を返す。
汎用 Recipe / Node 宣言コンパイラ / Plan / 動的 Product ストアを最終的に廃止する。
プラグインには実際に必要な置換点を型付きインターフェースとして残す。

目的は機能追加時に変更する契約を減らし、実装と依存宣言の二重管理、他 Node の Pass 借用をなくすこと。
クラス数や描画速度の改善自体は保証しない。PSO・アルゴリズムを持つ描画部品は必要なら残す。

採用の条件は、現存する利用者の移行先を示せること。任意 Recipe を必要とする利用者が見つかったら、
黙って機能を落とさず、対象の明示構築関数を追加するか、この案の適用範囲を再検討する。

## 2. 現行調査の根拠と限界

| 確認箇所 | 確認したこと | 移行先 |
|---|---|---|
| Renderer/Private/Pipeline/RenderPipelineRecipe.cpp | 標準構成は固定 ID 群と設定による除外 | 標準パイプライン構築関数と設定 |
| XeSS/Native/XessUpscaler/Private/XessUpscalerModule.cpp | Taa を外し Upscale 前へ挿入、世代通知 | アップスケーラ選択と登録世代 |
| XeSS/Native/XessUpscaler/Private/XessUpscalerNode.cpp | AfterPostProcess で内部解像度色を読み、出力解像度色を返す | 型付きアップスケーラ入力/出力 |
| Renderer/Public/ZnRenderer/Pipeline/RenderPipelineCapabilities.h | ジッタ選択と Picking がサービス | 具体的なサービスへの参照 |
| Renderer/Private/RenderSystem.cpp | viewport ごとの実体、世代検査と再構築 | viewport ごとの実体は維持 |
| Renderer/Private/Pipeline/Nodes/PostProcessNode.cpp | Velocity / SSR の内部 Pass を検索して呼ぶ | 構築側が入出力を直接接続 |
| Renderer/Private/Lighting/SsrPass.cpp | 前後処理で隠れた履歴ハンドルを共有 | フレーム内の戻り値/引数 |
| RendererTests/Private/RenderPipelineNodeTest.cpp | 置換・無効化・再構築・失敗時保持を検証 | 動作契約を新 API のテストへ移植 |

上表の Renderer は Engine/Sources、XeSS は Engine/Plugins 配下。
実装・呼び出し側は上記を確認したが、Samples、エディタ、診断 API、全テストの利用者監査は未完了。
公開ヘッダに AddNode / 明示 Recipe が存在するため、「利用者はいない」とは扱わない。
多数の既存未コミット変更がある。実装時には対象ファイルの差分を再取得し、他作業を保護する。

## 3. 到達する構造

```text
RenderPipeline（viewport ごとの描画部品・選択済みサービスの所有）
  ├ ScenePrepare：scene のシミュレーション等を engine frame ごとに一度
  ├ ViewPrepare：解像度・ジッタ・必要入力・view 状態を確定
  ├ BuildMain / BuildDebug / BuildWireframe：型付き入出力を明示接続
  └ CommonOutput：各分岐からの表示結果へ共通オーバーレイ
                  ↓
       RenderGraph：GPU read/write・バリア・寿命・実行
```

構築関数は処理の接続を記述し、shader 定数や draw / dispatch の詳細は各描画部品に置く。
巨大な Render() に全アルゴリズムや全 GPU 資源を戻さない。意味のある段階で補助関数へ分割する。
Node と Pass を一律に統合・改名しない。ただし IRenderPipelineNode のライフサイクル・登録を前提にする部分は移す。

### 入出力のルール

- GBufferOutputs / LightingInputs / SsrOutputs 等、機能ごとの狭い構造体を使う。
- 各機能へ全資源を格納した可変コンテキストを渡さない。device 等の共通サービスと描画入力を区別する。
- 必須入力の欠落は構築側の不備として診断する。Optional は正常に省略できる入力だけ。
- SceneColor の各段階をローカル変数・戻り値で明示する。登録済み RG 実行ラムダが後から変わる外側変数を参照しない。
- 既存 RG ハンドルは GPU リソース識別子であり、色の段階や HDR/SDR の意味を自動検証しない。
  入出力の形式・解像度・色空間は型の契約と境界での検証に残す。
- 同一物理資源は 1 グラフへ一度だけ Import。以後は同じハンドルを渡す。RHI バリア API は変更しない。
- GPU 依存を表せば意味上の描画順まで自動導出できる、とは考えない。

## 4. 具体的な接続と状態

### Velocity

収集前に view の必要入力を確定する。初期対象は Velocity のみ。
標準機能の有効条件と選択済みアップスケーラの要求を集約し、Collect と生成側で同じ結果を使う。
パス名や Product 名から依存を解く新しい汎用コンパイラは作らない。

要求の理由は TAA、External、MotionBlur、Velocity 表示、水の書き込み先確保に分ける。
水の描画パケットが収集後にしか確定しない場合は、収集前の scene 情報から必要性を判断する入口を調査する。
それがなければ水に関する収集を保守的に行い、空リストによる実生成の省略は収集後に判断する。
水のための出力先確保と、動的物体の Velocity 描画リスト要求を同じフラグと決めつけない。
PT・正射影・ShowFlags・解決済み MotionBlur パラメータを共通判定に含める。

Velocity を水より前に生成し、水はそのハンドルへ追記する。TAA / MotionBlur は受け取るだけ。
DOF へ新しく Velocity が届くことによる画質変化は構造変更と分ける。
最初は従来 DOF に届く条件を明示的に維持し、変更するなら別の挙動変更として差分を検証する。
現行の MB への無効ハンドル渡しは、現行コードで落ちるテストを作ったうえで別差分として修正する。

### SSR

前半は反射出力と、当該フレームの履歴書き込み先を返す。反射出力の有効性と Capture の必要性は別の値。
初回やリサイズ後は反射が無効でも、Import 済みなら Capture を行う。
構築側がその書き込み先と所定段階の SceneColor を Capture 関数へ渡す。
Capture は PostProcess の有効無効に関係なく、標準 SSR が履歴を準備した場合に登録する。

TAA 構成では TAA 後・DOF/MB/Bloom 前。External 構成ではアップスケーラ前の内部解像度 SceneColor。
Capture のみを独立に無効化する公開設定は設けない。標準 SSR の構築手順として前後を対で実行する。
HistoryTexture の実行後 WasWritten による確定を維持する。構築だけで履歴を有効化しない。
履歴書き込みが cull されず、同一物理資源を二重 Import しないことを検証する。

### 分岐・状態・寿命

Main / DebugView / Wireframe の実行集合を現行 Plan の結果と照合して移植する。
DebugView を「何もしない分岐」にしない。表示に必要な GBuffer や Velocity 等を生成する。
PathTracer の現行経路も監査する。PrepareScene は view 分岐やポスト処理の有効性から独立して維持する。
シーン準備で最初の view の設定が scene 全体の準備を決めてしまわないよう、既存入口を確認する。
履歴は ViewportHistory、SDK コンテキストは viewport 専用サービス、RG ハンドルはフレーム内に置く。
同一パイプライン実体の構築は直列という現行契約を維持し、多 view 並列化は別作業とする。

## 5. 残す拡張点と削る自由度

新しい型名は仮称。スロットは各 1 実装を明示選択し、未知 ID・重複登録は構成確定時に失敗させる。
登録簿は ID と factory・所有プラグイン・対応機能のメタデータまで。位相/依存/成果のグラフは持たない。

| 現行 | 移行後 |
|---|---|
| Taa Disable + Upscale 前へ XeSS を挿入 | Temporal 選択（Off / TAA / External）。External 実装は view 準備とグラフ構築の入口を持つ |
| ITemporalJitterProvider の動的検索 | 選択済み実装への直接参照。ジッタ解決と実行が同じ実装に対応する |
| Upscale Replace | 出力解像度への変換サービス。External 出力または標準リサンプルから OutputColor を構成 |
| Tonemap Replace | 型付きの出力変換サービス。露出・出力解像度色を受け、SDR 色と必要なら HDR 色を返す |
| Ssr Disable | パイプライン設定による標準 SSR 前後処理の無効化 |
| Picking Disable / 能力検索 | 任意の Picking サービスを生成時に注入し、要求/結果を明示アクセス |
| EditorHud Disable | 明示設定で共通オーバーレイを省略 |
| 任意 AddNode / InsertAfter / Before / SetParam | 廃止予定。実利用を棚卸しし、必要な挿入点のみ型付きで設計してから移行 |

初期段階では未知の将来用途のための自由な callback 列を追加しない。
既存利用に必要な挿入点が見つかった場合は、その位置・入力・出力・所有者・同位置の順序を明記する。
文字列の After/Before や汎用 priority 列によって旧 Plan を名前だけ変えて再実装しない。

### XeSS の必須条件

- view 定数生成前に内部解像度とジッタを解決する。実際の dispatch と選択状態を一致させる。
- TAA はポスト前、現行 XeSS はポスト後という配置を維持する。一つの固定位置へ無理に揃えない。
- 内部解像度 SceneColor と出力解像度 UpscaledColor を区別し、露出・Velocity・リセット情報を明示入力にする。
- r.XeSS 等による選択変更は同期点で構成世代を更新し、安全なタイミングで実体を置換する。
- provider / SDK 非対応を GPU 実行直前まで遅らせない。構成確定時に診断する。

### 再構築・DLL unload

構成変更は候補設定の検証 → 実体生成 → GPU 使用終了の確認 → 置換の手順にする。
PSO は構成生成時に取得し、初見 PSO 作成を BuildGraph に移さない。
通常の構成変更失敗時は、旧実装が生存する限り旧構成を保持し、失敗を報告する。
アンロード時は新規利用を止め、該当プラグインの生成済み実体・factory・callback・登録済み RG ラムダ・GPU 使用を
全て解放/完了してから DLL を外す。安全な組み込み構成への移行が失敗したらアンロードを拒否する。
「旧構成保持」を理由にアンロード済み DLL の実体を残さない。
現行 RenderSystem の再構築呼び出し側と待機責務を監査してから変更する。先回りの mutex は足さない。

## 6. 廃止する仕組みと代わりの保証

| 廃止候補 | 代わりに保証するもの |
|---|---|
| Requires/Produces/Modifies の汎用宣言、Product arena | 型付き入出力、構築境界の有効性・形式検証 |
| Node のトポロジカルソート、Phase/priority | C++ 構築順と明示的な値の受け渡し |
| QueryCapability / FindNode | 必要なサービスや部品を所有者から明示的に渡す |
| Recipe の任意編集・コンパイル | 狭い構成設定と provider 選択の検証 |
| LastKnownGood Plan | 構成実体のトランザクションと unload 拒否 |
| DescribePlan | 選択構成・入力要求・登録された RG Pass・スキップ理由の診断 |

依存循環検査や任意組み替えの検証機能は失われる。C++ の任意の誤った接続をコンパイルだけで全て検出できるとは主張しない。
RenderGraph の資源検証・GPU validation・入出力契約テストを維持する。
既存診断コマンド/API の返却型が Plan に依存していれば、利用者を列挙して変更する。
診断情報は実行で記録する。別の手書き宣言カタログを新設して二重管理へ戻さない。

## 7. 移行順

1. 利用者監査：Engine/Sources、Engine/Plugins、Samples、Docs の Recipe / Plan / AddNode / Capability / Product / 診断参照を列挙。
   各本番利用・テストを「移行先」「廃止する自由度」「未決定」に分類。未決定の本番利用が残る間は旧 API を削除しない。
2. 現行の動作基準：分岐、HDR、内部/出力解像度、async Bloom、履歴、プラグイン切替を記録。
   MB の既存不具合は専用テストと修正差分で分け、基準画像を黙って変更しない。
3. Velocity / SSR の入力・出力を値で接続する形へ変更。旧 Node は一時アダプタとして利用可能。
4. 型付きサービス選択を追加し、XeSS と公開置換点の利用者を同時移行。
5. Main / DebugView / Wireframe を明示構築へ移す。描画部品の重複所有や PSO の二重初期化を避ける。
   開発中は旧経路と比較できる入口をコマンドラインまたはテスト設定に限定して用意し、移行完了時に除去する。
   同じ view/history に新旧双方を同じフレームで走らせない。
6. 旧 Recipe/Plan/Product store/NodeRegistry を、移行済みの単位から削除。
   旧 API を新 API へ無条件に成功させる互換 shim や恒久的な二重パイプラインを残さない。
7. RenderPipeline.md とプラグイン/API/診断文書を新契約へ更新し、提案を実装済みへ移す。

最初の実装着手範囲は 1～3。全削除を一括で行わないが、到達点は旧コンパイラの廃止と明記する。
FXAA 等のファイル統合は主目的ではなく、移行後に不要なアダプタが残った場合だけ整理する。

## 8. 検証と完了条件

- 新旧比較：同じ設定・入力・分岐で RG 登録内容と出力を比較。GPU ビット一致を前提にせず既存の判定基準を使う。
- 機能：AA Off/FXAA/TAA/External、MB 単独、動的物体（legacy/meshlet）、水、DOF、SSR 初回/連続/リサイズ/カット。
- SSR：PostProcess 無効でも履歴取得が走る。未実行グラフや書き込みなしの履歴は有効にならない。
- 出力：Main/DebugView/Wireframe、PT、複数 viewport、HDR/SDR、内部/出力解像度、共通オーバーレイと Picking。
- 拡張：Tonemap/Upscale 置換、XeSS on/off、provider 不在/重複、再構築失敗、プラグイン unload。
- 寿命：同一物理資源の Import 1 回、SDK/履歴の所有、async Bloom の入力と重なり、初見 PSO 作成なし。
- テスト移植：アルゴリズム単体テストを残す。旧 Plan の順番検証だけを削除して品質保証まで捨てない。
  必須入力を切る・MB を no-op にする等で、対応するテストが失敗を検出できることを確かめる。
- Verify.ps1 による presubmit・再生成・build・関連テスト、および -SkipTests -RenderChecks。
  GPU テストは通常 DebugLayer、GBV は代表テストと RenderCheck の gpu-validation。閾値は緩めない。

完了条件：全利用者の移行、旧構成コンパイラの参照除去、関連ビルド/テスト成功、描画比較結果と残る制約の説明。
現時点では文書作成のみ。ビルド・GPU 実行による成立性は未確認。

## 9. fable へのレビュー依頼

結論ありきにせず、現行ソース/呼び出し側と照合して次を評価してほしい。レビュー専用で編集・実装・コミットは不要。
他エンジンは公開資料だけを扱い、UE / GPL を含め外部エンジンのソースは読まない。

1. 任意 Recipe を捨てる損失に対して簡素化の利益は十分か。既存利用者で移行できないものはあるか。
2. 新しいサービス選択や必要入力集約が、旧コンパイラを別名で再導入していないか。
3. scene/view の準備順、Collect、Velocity、水、PT、TAA/XeSS の段階は成立するか。
4. SSR の初回・Capture 保持・PostProcess 無効・履歴確定に穴がないか。
5. HDR、Picking、デバッグ分岐、DLL unload、再構築失敗、診断の契約を落としていないか。
6. 型付き入出力が巨大な可変コンテキストや多量の転送コードになる危険はあるか。
7. 代替案として、現行構成を残して借用のみ除去する方が合理的なら、具体的な根拠を示してほしい。

回答形式：採用/条件付き採用/不採用、優先度付き指摘（条件→結果→ファイル:行）、修正案、最小の実装範囲。
事実・推測・未確認を区別し、実行していない検証や作業ツリーの状態を断定しない。
