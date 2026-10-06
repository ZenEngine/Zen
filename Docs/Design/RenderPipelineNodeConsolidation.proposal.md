# 描画 Node / Pass の責務整理案

日付: 2026-10-06。状態: Claude Code の初回レビューを反映した改訂案・未実装。
現行の正本は RenderPipeline.md。本書は採用済みの仕様ではない。改訂部分の Claude 再レビューは未実施。

## レビュー後の結論

推奨を B から B' に修正する。最初に直すのは Velocity の入力欠落と他 Node の Pass 借用であり、
FXAA のクラス統合ではない。Node / Pass の分離自体には、独立した描画テストという実益がある。
FXAA の統合は可能だが優先度を下げる。SSR は履歴接続を明示化し、後半処理を PostProcess から独立させる。

レビュー原文: [Claude Code レビュー](../../Saved/Reviews/NodePass-20261006/claude-review.md)。
[初版](../../Saved/Reviews/NodePass-20261006/proposal-v1.md)も同ディレクトリに保存した。

レビュー結果への留保:
- 冒頭の「作業ツリーはクリーン」は誤り。親の git status で多数の既存変更を確認している。
  Claude には現行作業ツリーを基準に読むよう依頼した。原文を保管し、この誤記は採用しない。
- 原文の P0 は全利用者に発生する障害ではなく特定設定・構成の問題。優先して修正するが、GPU での再現は未実施。
- 同じ SsrNode を 2 個積む例は、同一分岐の producer 重複が Plan で拒否されるため、
  そのまま到達可能な不具合例とは扱わない。自分を FindNode し直す不要な参照は除去する。
- RG ハンドルを値渡しにしても、パイプライン全体の多 view 並列安全性が保証されるわけではない。
- 「履歴が N フレーム無効なら警告」は Capture 欠落の厳密な検証にはならないので初期案には採用しない。

## 目的と判断

構成に参加する描画単位と、その実装・状態の所有境界を揃える。Node と RenderGraph Pass の責務分離は維持する。
今回の実装候補は Velocity / SSR に限り、他 Node の内部 Pass を借りる実装をなくす。
クラス数の削減自体を目的にしない。再利用・単体検証に実益のある描画部品は残す。

採用候補は B'。今回の作業は案の作成とレビューのみで、コード変更・コミットは行わない。

| 案 | 内容 | 判断 |
|---|---|---|
| A | 全 Node / Pass を機械的に統合 | 履歴共有・複数実行時点・部品テストを壊すので不採用 |
| B | 単純な一対一を統合し、横断呼び出しを成果接続へ移す | 初版。レビューで統合の優先度を下げた |
| B' | Velocity / SSR の借用除去と状態の値渡しを先行。部品分離は維持 | 改訂後の推奨 |
| C | O3DE 相当の ParentPass ツリー、スロット接続、テンプレート資産を全面導入 | 別件。現状の問題解決には変更範囲が大きすぎる |

## 確認した事実

- FxaaNode は FxaaPass を所有し、設定判定・HDR/SDR 選択・Product 接続を行う。FxaaPass は PSO と RG 登録を持つ。
  同じ PSO 実体を二重生成しているという意味の「二重持ち」は確認されていない。
- PostProcessNode は VelocityNode / SsrNode を FindNode し、Pass() 経由で追加処理を呼ぶ。
- TaaNode も Velocity が未生成なら VelocityNode::Pass() を借りて生成する。
- SsrNode::BuildGraph は自身の _ssrPass を直接使わず FindNode<SsrNode>() で検索し直す。
- SsrPass::AddPasses と AddSceneColorCapture は _frameColorHistory / _colorHistoryImported を介して対になる。
  Capture を別 Node に移すだけでは成立しない。履歴を同一 RG に二重 Import するのも禁止。
- VelocityNode は現状 Temporal AA・水・Velocity デバッグ表示で生成する。MotionBlur 単独の要求はここに入っていない。
- SsrPass / VelocityPass / BloomPass には直接呼ぶ RendererTests がある。テストを捨てる統合はしない。
- SsrNode / VelocityNode は他 Node の具象依存を理由に sealed 登録されている。
  ただし sealed は同 ID の再登録・登録解除に対する制限。Recipe の Disable / 別型への Replace は防がない。
- CollectNode はレガシー経路の Velocity 描画リストを現状 TAA / External 時だけ収集する。
  VelocityNode の条件変更だけでは MotionBlur 単独の動的メッシュに十分な入力が揃わない。

主要根拠: Private/Pipeline/Nodes/{Fxaa,Ssr,Velocity,Taa,PostProcess}Node.cpp、Private/Lighting/SsrPass.cpp、
Private/Pipeline/Nodes/DefaultRenderPipelineNodes.cpp、RendererTests/Private/{SsrPassTest,MeshletVisBufferTest,PostProcessPassTest}.cpp。
相対パスは特記以外 Engine/Sources/Renderer 配下。

## 責務の契約

1. Node = Recipe が構成する実行単位。依存・実行位相・有効条件・RG 構築を持ち、必要なら PSO ハンドルも直接所有する。
   一つの Node が複数 RG Pass を登録してよい。RG Pass ごとに Node を増やさない。
2. RenderGraph = GPU リソースの read/write、バリア、寿命、GPU 実行。Node の Product 依存はこれを代替しない。
3. 再利用部品 = 明示的な入力を受ける描画処理。Recipe / FindNode / Product ストアを知らない。
   複数の本番呼び出し元、または複雑なアルゴリズムの独立テストに実益がある場合に残す。名称の全面変更はしない。
4. 永続履歴は従来どおり ViewportHistory。フレーム内の RG ハンドルは値として Product / PassData に渡す。
   Node にフレームごとの RG ハンドルを隠して後の別 Node に借りさせない。
5. Capability はジッタ選択や Picking のような本来のサービスに限定する。
   Pass() を GetRenderer() に変えたり、描画部品の貸し出し Capability を量産して同じ結合を残さない。
6. Node 名・既存公開 ID・外部プラグイン API は初期段階で変更しない。
   sealed を Recipe 操作の保護とみなさない。欠落・置換は Product 契約と実行時診断で扱う。
   sealed 解除は借用除去と独立の判断にし、Ssr の公開操作を Disable から Replace へ勝手に広げない。

## 具体策

### 1. FXAA の統合は任意の後続作業

FxaaNode に device 参照、SDR/HDR PSO、内部の RG 登録関数を移す。
FxaaPass の独立した本番利用がないことをリポジトリ全体検索で確認してから削除する。
有効条件、HDR の紙白換算、出力フォーマット、Recipe ID は変更しない。
PSO は従来どおり構成検証後の生成時に取得し、BuildGraph で初見生成しない。
直接の FXAA テストは現状見つかっていない。実施するなら SDR/HDR それぞれの有効・無効経路を RG 出力まで検証する。
今回の最初の実装範囲には入れない。

### 2. Velocity の生成を前段へ集約する

VelocityNode が最初の生成を担当し、Water は既存ハンドルへ追記、Taa / PostProcess は成果を消費する。
TaaNode / PostProcessNode の Pass() 借用と遅延生成を削除する。

生成要求は解決済み view 設定から決める。Temporal AA / External upscale、水、Velocity 表示に加え、
MotionBlur 単独時も含める。MotionBlur の有効条件（PT でない、透視投影、ShowFlags、有効なパラメータ）を
共有関数へまとめ、Collect の Velocity 描画リスト収集と VelocityNode の生成の両方に反映する。
水の描画リストがまだない収集時点と、収集済みリストを使える生成時点を混同しない。
水だけの要求は既存の生成条件を保つ。水の存在を収集前に確定できる入口が必要なら別途調べる。

前段へ移すと MB 単独で生成した Velocity が DOF にも届く。最初の変更では従来 DOF に届いていた条件
（Temporal AA / External・水・Velocity 表示）を維持し、MB 単独要求で追加した Velocity は DOF へ渡さない。
この互換条件は明示してテストする。DOF の品質改善は後続の挙動変更として扱う。

消費側は構成時の producer 要求とフレーム内の有効性を分ける。Taa / PostProcess の Requires、Water の Modifies
などで Velocity producer の欠落を検出する案を第一候補とする。これは「消費機能が無効でも producer ノードは必要」
という静的契約であり、GPU の Velocity 生成は実行時条件で引き続き抑止する。
既存の Disable テスト表に Velocity 欠落を追加し、Main / DebugView / Wireframe の分岐整合を実装前に確認する。
無効でも正常な分岐と、必須入力欠落の構成不備を区別し、欠落を黙って正常扱いにしない。
外部プラグインが独自に Velocity を要求する契約を既存 API と照合し、標準 TAA だけを前提にしない。

確認した不具合経路: PostProcessNode は現在、ローカルの velocityProduct を取得した後で ctx.Write しても
MotionBlurInputs には取得済みの値を渡す。AA Off / FXAA、水なし、Velocity 表示以外、PT 無効、透視投影で
MB が有効な場合、MotionBlurPass が無効入力として処理を省略する。ソース上で確認、GPU 再現は未実施。
最初に現行コードで失敗する画像テストを作る。カメラ移動に加え、レガシー描画と meshlet の動的物体も確認する。
構造変更だけでなく、不具合修正による描画変化として説明する。

### 3. SSR の履歴取得を明示した実行単位にする

SSR の反射生成は現位置、色履歴取得は DOF / MotionBlur / Bloom 前の内部解像度 SceneColor を維持する。
TAA 構成では TAA 後、External 構成では XeSS の resolve 前である。全構成で「Temporal resolve 後」とは定義しない。
SsrNode の前半で履歴を一度だけ Import し、内部成果 SsrHistoryCaptureTargetProduct（仮称）へ
当該フレームの書き込み先 RG ハンドルを公開する。後半の SsrHistoryCaptureNode（仮称）が
それと SceneColor を読み、同じハンドルへ copy shader を登録する。

- Capture 用 PSO は CaptureNode が生成時に PsoCache から取得する。
- SsrPass の hidden な _frameColorHistory / _colorHistoryImported の前後呼び出し契約を明示入力・戻り値へ変更する。
  詳細 API は直接テストと一緒に設計する。永続的な HistoryTexture の所有は動かさない。
- CaptureTarget は SSR 前半で Import したら必ず公開する。prev の valid や SSR term の有効性は条件にしない。
  初回・リサイズ後も Capture を実行して履歴を立ち上げる。SSR 無効で Import しないときだけ公開しない。
- 履歴の swap / valid 化は HistoryTexture::Import が登録する AddPostExecute / WasWritten のまま維持する。
- 読み手の反射処理と書き手の Capture の RG read/write 宣言はそれぞれ必要。
- SSR を Recipe から外す・差し替える場合の Capture の扱いを契約化する。
  初期案は Capture 側を Optional にし成果なしなら no-op。標準の SSR 履歴を使わない代替実装に依存を強制しない。
  標準 SSR が動くのに Capture だけ外された構成への対処は未決定。単に標準 Recipe で同時に追加しても
  明示 Recipe から片方だけ Disable できるため、それだけでは契約にならない。
  初期実装前に、標準 SSR 専用の構成検査または必須の書き手を表す契約を比較し決める。
  不明確なまま警告だけで成功扱いにはしない。この点が未解決なら SSR 分離を着手範囲に含めない。
- SsrPassTest の直接検証を維持し、新たに前半/後半の接続を通した連続フレームの検証を追加する。
- PostProcess を Disable しても Capture が継続するテストを追加する。現在は検証を通るが Capture も失う。
- SsrProduct の公開型は変えず、新しい CaptureTarget は InternalProducts.h に置く。
  「Product の存在」と「SSR term が有効」を区別し、現行コメントとの不一致も訂正する。

### 4. PostProcess の分解は次段階

当面は PostProcessNode を DOF / MotionBlur / Bloom の内部固定構成として残す。
外部から個別の挿入・差し替えが必要になったものだけ Node へ分ける。
SSR Capture の新しい実行位置は既存 BeforePostProcess 内の Taa と PostProcess の間に明示する。
位相 + priority が先に効くため、After/Before を書くだけで任意の位相順を覆せるとは扱わない。
候補位置は BeforePostProcess, 5（Taa は 0、PostProcess は 10）。
XeSS は AfterPostProcess, 0 なので後ろに来る。これは現行の入力解像度・描画順を維持するための意図した配置。

Bloom async は DOF 前の入力で Pyramid を作り、DOF/MB 後に合成している。この重なりと入力を維持する。
もし後日 Node 化する場合は Pyramid と Composite を分け、フレーム内成果でつなぐ。
ParentNode 基底・汎用ツリー・JSON 資産化・新しいグラフコンパイラは今回追加しない。

他の具象依存（Collect → GBuffer/Shadow、Lighting → Subsurface、Environment → Lighting/Sky、
CloudShadow → Sky、DebugView → GBuffer、RenderPipeline → PathTracer）は今回の対象外。
個別の再利用・寿命を調べず一律に禁止しない。

## 移行順と検証

1. 調査: 本番・テスト・プラグインの呼び出し元と所有を棚卸し。既存未コミット変更を保護。
2. 現行で落ちる MB の描画テストを追加し、Velocity の収集/生成要求を前段へ集約。
   TAA Off + MotionBlur、水、External、DebugView、PT、正射影、レガシー/meshlet を確認。ここを最初の実装範囲とする。
3. Recipe で Velocity 欠落・Ssr を別型へ置換した場合の契約を検証。
   null ガードだけで成功扱いにはせず、代替 SSR に標準履歴取得が不要な場合と構成不備を区別する。
4. Capture 欠落契約を決めてから SSR の前後処理を値で接続。
   複数フレーム、初回、リサイズ、カメラカット、view 切替、SSR off/on、PostProcess 無効を確認。
5. 当該 Pass() / FindNode の除去を検索で確認。差し替え・無効化の契約テストを更新。
   sealed の解除と FXAA 統合は独立の後続判断とする。
6. 採用・実装時に RenderPipeline.md を更新。公開拡張契約に変化があればプラグイン側も同時更新。

検証は Verify.ps1 の presubmit / 再生成 / build / 関連テストと、描画変更時の -SkipTests -RenderChecks。
Renderer / RendererTests / RenderIntegrationTests と XeSS を変更範囲に応じて対象に含める。
「Product が存在する」だけでなく、MotionBlur へ有効な Velocity が届くこと、SSR の履歴が次フレームへ
反映されることを観測する。GBV、同一物理テクスチャの二重 Import、非有限値、履歴不連続を検出する。
画像しきい値・allowedWarnings を緩めない。GPU / cooked 不足は未検証として明記する。

## Claude Code への初回レビュー依頼（実施済み）

提案への同意を前提にせず、現行 .cpp と呼び出し側を読んで次を評価してほしい。

- B は過剰か。Node / Pass の分離を残すべき具体例、またはもっと小さい改善案はあるか。
- Velocity の前段集約は water / External / PT / 正射影 / MotionBlur に対して成立するか。
- SSR の単一 Import、履歴 swap / valid、Capture の必須性、TAA / XeSS 後の配置に穴はないか。
- 既存 Recipe / Product / Plan で表現できるか。新しい契約追加が必要なら最小限は何か。
- テスト入口を潰していないか。性能・PSO 作成時点・DLL unload・多 view の寿命を悪化させないか。

出力: 採用可否、優先度付き指摘（条件 → 結果 → ファイル:行の根拠）、修正案、推奨する最初の実装範囲。
未確認と事実を区別。レビュー専用でファイル編集・コミット・別エージェントへの転送はしない。

## 比較に用いた公開資料

- O3DE Pass System: https://docs.o3de.org/docs/atom-guide/dev-guide/passes/pass-system/
- O3DE PassTemplate: https://www.docs.o3de.org/docs/atom-guide/dev-guide/passes/pass-template-file-spec/
- Unity URP custom pass: https://docs.unity.com/en-us/engine/6000.0/manual/render-pipelines/universal-render-pipeline/customizing-urp/custom-rendering-pass-workflow-in-urp
- UE RDG（公開説明のみ。エンジンソースの参照・引用なし）: https://dev.epicgames.com/documentation/en-us/unreal-engine/render-dependency-graph-in-unreal-engine

他エンジンの構造に合わせることを採用理由にはしない。上記からのコード移植はない。
