# Zen Runtime Targets — ランタイムの起動・接続・操作対象の選択

エディタ(と CLI/MCP)が、ローカル/別 PC/コンソール開発機で動くランタイムに**起動時に自動接続**し、
必要なら**後から接続**し、複数あるときは**どれを操作するか選ぶ**ための設計。

**最優先の目標**: 複数のエディタと複数のランタイムを同時に起動しても、**操作が絶対に混線しない**。
便利な発見・管理 UI はその後。

---

## 0. 原則

- **通信路は 1 系統**(TCP + 既存の長さ前置き ZPRB フレーム)。ローカルも loopback の同じ経路を通す。
  ローカル専用の別経路(パイプ・共有メモリ)を作らない —— 毎日のローカル開発がリモート経路のテストを兼ねる。
  コンソール固有の通信路が要る場合は、プラットフォームプラグインが「ストリーム」実装だけを差し替える(上のプロトコルは同一)。
- **見つけ方の主役は起動引数**。起動した側が相手を知っているので発見・ポート衝突・取り違えが起きない。
  「後から接続」は頻度が低い経路として足す(§6)。
- **固定値で相手を決めない**。ポート番号・「同じ Device の同じ用途」・「最初に見つかったもの」で個体を決めず、
  ID(§2)で照合する。
- **勝手に宛先を変えない**。操作対象が落ちても別の候補へ自動で切り替えない。
- **編集ビューポートのシーン同期は選択に左右されない**。固定の接続先(自分が起動した編集用ランタイム)だけに流す。

## 1. 区別する軸(混ぜない)

旧案の Owned / Attached は「用途」と「起動元」を 1 語にまとめていたので廃止し、独立した 4 軸で持つ。

| 軸 | 値の例 | 決め方 |
|---|---|---|
| **用途 (Purpose)** | 編集ビューポート / ゲーム実行 / プレビュー / サムネイル | 起動引数でランタイムへ渡し、ハンドシェイクで申告 |
| **起動元 (Origin)** | このエディタ / 別のエディタ / 手動起動 | LaunchId の照合結果(§2) |
| **接続状態 (State)** | 未接続 / 接続中 / 接続済み / 非互換 / 応答なし | 接続管理が持つ |
| **機能 (Capabilities)** | ログ / コンソール / シーン同期 / キャプチャ / プロファイラ | ハンドシェイクで自己申告 |

- 操作対象の一覧に**出すかどうかは用途だけ**で決める(ゲーム実行は出す・プレビュー/サムネイルは隠す・編集ビューポートは固定項目)。
- 起動元は「一覧の並び・既定選択・自動再接続の可否」に効く。表示可否には使わない。

## 2. 識別子

| ID | 意味 | 寿命 | 作り方 |
|---|---|---|---|
| **ProjectId** | 何のプロジェクトか | 永続(VCS 管理) | `.znproj` の GUID |
| **WorkspaceId** | どの作業コピーか | 作業コピーの場所 | 正規化した `.znproj` 絶対パス + マシン名のハッシュ |
| **EditorInstanceId** | どのエディタプロセスか | プロセス | 起動時に生成 |
| **RuntimeInstanceId** | どのランタイムプロセスか | プロセス | 起動時に生成 |
| **LaunchId** | どの起動要求に対応するか | 1 回の起動(再接続しても不変) | 起動元が生成し起動引数で渡す |
| **SessionId** | どの接続か | 1 本の TCP 接続 | 接続ごと(現 `RuntimeChannel.ConnectionEpoch` の置き換え) |
| **LaunchSlot** | 起動設定内の枠(`Client1` 等) | 起動設定 | 起動設定が持つ名前 |

- WorkspaceId を `Saved/` に置く生成 GUID にしないのは、フォルダごとコピーすると同じ値が複製されるため。
  パス由来なら移動で値が変わるが、困る場面はほぼ無い。
- **自動再接続は同じ RuntimeInstanceId に限る**(瞬断からの復帰)。プロセス再起動後の引き継ぎは **LaunchSlot** に結び付ける
  (再起動で LaunchId/RuntimeInstanceId は新しくなるが枠は同じ)。「同じ Device・同じ用途」では Client1/Client2 を区別できないので使わない。

## 3. 互換性とビルド識別

- **Build ID**(表示・シンボル照合・クラッシュレポート用)と **通信スキーマのハッシュ**(接続可否)を分ける。
- 当面の接続条件は **EditorRuntime スキーマ全体のハッシュの完全一致**。不一致は一覧に「非互換」として理由付きで出し、接続しない
  (ZPRB は同一ソース由来 2 バイナリ間の契約。黙ってメッセージを捨て続けるより早く分かる)。

## 4. 起動時接続(主経路)

1. エディタは `RuntimeChannel` を **OS 任せのポート(0)** で loopback に bind する。
2. 起動するランタイムへ `--editorlink=<port>` を渡す(将来: `--editorlink=<host:port> --launch=<LaunchId> --purpose=<...>`)。
3. ランタイムは `--editorlink` があるときだけ接続する。**無ければどのエディタにも繋がない**(手動起動・スタンドアロン)。
   `--noeditorlink` は指定があっても切る明示の口。
4. listen に失敗したエディタは**黙らない**(エラーログ+トースト)。ランタイムには `--editorlink` を渡さない
   (別エディタへの混線より、繋がらない方が安全)。

接続の向きは「ランタイム → エディタ」。エディタは先に待っているので待ち合わせの競合が無い。

## 5. ハンドシェイク(TargetHello)

現在は「TCP 接続の成立=ハンドシェイク」だが、複数接続を見分けられないので、最初の 1 通を **レイアウト固定の `TargetHello`** にする
(ZPRB の版数ハッシュに依存しない唯一のメッセージ)。

- magic / プロトコル版数 / **通信スキーマのハッシュ** / Build ID
- RuntimeInstanceId / LaunchId(あれば) / 用途 / LaunchSlot / 表示名(`--instance-name` で上書き可)
- ProjectId / WorkspaceId / プラットフォーム / ビルド構成 / pid / ホスト名 / 現在のレベル
- Capabilities

エディタは自分が発行した LaunchId の表を持ち、**表に無い LaunchId の接続には編集用の経路(シーン同期・ギズモ等)を開かない**。

> 実装メモ(段階 1): 今の `TargetHelloMsg` は通常の ZPRB メッセージ(EditorLinkMessages.h)で、フィールドは
> runtimeInstanceId / launchId / purpose / instanceName / processId / projectDir まで。レイアウトが違う相手の Hello は
> TryRead が失敗する=「身元を名乗らない接続」として拒否し、エディタは Output Log+トーストで知らせる
> (「ランタイムが古い → 再ビルド」)。版数・スキーマハッシュ・Build ID・ProjectId/WorkspaceId は未実装。

## 6. 後から接続(副経路)

- ランタイムが待ち受け(開発ビルドのみ・オプトイン)、エディタから接続する。向きがここだけ逆になるが、接続後は同じ Session として扱う。
- 段階的に足す: ①host:port の手入力 → ②同一 PC の発見ファイル(`%LOCALAPPDATA%/Zen/Instances/<RuntimeInstanceId>.json`。
  古いファイルは **pid + プロセス開始時刻** で判定)→ ③LAN の UDP 告知 → ④プラットフォームプロバイダ(開発機の一覧と接続手段)。
- 一覧の既定表示は「同じ ProjectId かつ互換」。他プロジェクトは切り替えで表示(ログ/コンソール程度の操作は許可、シーン同期はしない)。

## 7. 認証

- loopback のみの間はトークン無し。
- **LAN(待ち受けを loopback 以外に開く)を入れる段階で認証も同時に入れる**。「開発ビルドだから不要」とはしない。
  - 起動時接続: 起動元が生成したトークンを起動引数で渡す。
  - 後から接続: ユーザー設定/チーム設定の事前共有トークン。
- 出荷ビルドでは待ち受け・告知をコードごと外す。

## 8. 送受信の宛先

エディタ側の `RuntimeChannel` を**接続ごとの Session** に分ける(現状は最後の接続で `_stream` が上書きされ、受信は全接続から混ざる)。

| 機能 | 宛先 |
|---|---|
| シーン同期 / ギズモ / ピッキング / 選択 / 地形編集 | **編集ビューポートの Session に固定** |
| コンソール / CVar / スクリーンショット / GPU キャプチャ / stats | **操作対象**(1 つ) |
| ログ | 全 Session を受け、ターゲット列で絞り込み(既定=操作対象+編集ビューポート) |
| Operations(CLI/MCP) | 操作対象(上と同じ 1 つの状態)。`runtime.select <名前|RuntimeInstanceId|pid|session>` で選ぶ(複数一致は**選ばずにエラー**で候補を列挙)。呼び出しごとの `--target` は持たない = UI とエージェントで宛先が食い違わない(決定 2026-09-27。Operations.md §6d) |

移行: 既存の `On<T>` ハンドラはまず「編集ビューポートの固定 Session」にだけ結ぶ。ターゲットを意識する機能(コンソール/キャプチャ)から順に
Session を受け取る形へ移す。

## 9. UI(最小)

```
[💾][↶][↷]        [▶][▾][⏸][⏭]        (普段)● Runtime: Connected
                        │              (他のランタイムがあるとき)操作対象 [● Standalone ▾]
                        └ Standalone Game で起動 / (将来)Launch On <実機>
```

- **起動(Launch)と操作対象は別の操作**。▶ は PIE 専用。たまに使う起動方法は ▶ 横の ▾ にまとめる
  (UE の Play ▾ / Launch と同じ扱い。起動設定の常設コンボは置かない)。起動したものは接続時に名乗り、自動で操作対象になる。
  起動していないランタイムへの後付け接続(段階 3)は操作対象側の入口に置く。
- **操作対象の選択は、編集ビューポート以外のランタイムが一覧にあるときだけ出す**。普段は従来の接続状態表示のまま。
- 操作対象の行: 状態の丸 / 表示名(ツールチップに用途・pid・起動元・プロジェクト)。
- 対象が落ちたら「○ Standalone」のまま残す(選択 UI も残る)。別候補へは切り替えない。ユーザーが選び直すと消える。
- 詳細な管理パネル(Session Frontend 相当)は後段。

## 10. 同一作業コピーの重複起動(接続設計とは別件)

- 別の作業コピー(WorkspaceId が違う)のエディタ同時起動は普通に許容する。
- 同じ WorkspaceId のエディタ 2 つ目は、**当面は起動を拒否して既存の窓を前面に出す**。
  ロックを無視して警告するだけでは書き込み競合(アセット保存・Saved・cook 出力・設定)は解消しない。
  読み取り専用モードは保存経路を全て塞ぐ必要があり高価なので、必要になってから。
- ランタイムの重複起動(マルチプレイ検証等)は自由。表示名は自動採番(`Standalone #2`)か `--instance-name`。

## 11. 段階計画と進捗

| 段階 | 内容 | 状態 |
|---|---|---|
| 0 | 固定ポート廃止(エディタ port 0 + `--editorlink=<port>`)・ランタイムは指定時のみ接続・listen 失敗の表示 | **実装済(2026-09-26)** |
| 1 | `TargetHello`・LaunchId 照合・接続ごとの Session 化・送受信の宛先(§8) | **実装済(2026-09-26)**。残: スキーマハッシュ/Build ID/ProjectId/WorkspaceId・同一インスタンスへの自動再接続 |
| 2 | ▶ ▾ の起動方法・操作対象の UI・Standalone Game 起動・ログの出どころ表示・Operations を操作対象へ | **実装済(2026-09-27・実機確認済)**。Operations からの選択/起動 = `runtime.targets` / `runtime.select` / `runtime.launch`(同日・実機確認済)。残: ログの絞り込み UI |
| 3 | 後から接続: host:port 手入力 | 未着手 |
| 4 | 同一 PC 発見ファイル・LAN 告知+認証・プラットフォームプロバイダ・管理パネル | 未着手 |
| 別件 | 同一 WorkspaceId のエディタ重複起動の拒否 | 未着手 |

### 段階 1・2 の実装メモ

- C++: 接続直後に `TargetHelloMsg` を送る(`EditorLinkSubsystem.cpp`。値は `--launch=` / `--purpose=editor|game` /
  `--instance-name=` / `--project=` の写し。purpose 未指定は `--embedded`→編集ビューポート、`--level`→ゲーム)。
- C#: `RuntimeChannel` = 接続ごとの `RuntimeTarget`(`RuntimeTarget.cs` / `RuntimeChannel.Targets.cs`)。
  - 既存 API(`On<T>` / `SendXxx` / `RuntimeConnected` / `ConnectionEpoch`)は**編集ビューポート**だけが宛先。
    `RegisterEditorViewportLaunch()` が発行した LaunchId で名乗った接続が編集ビューポートになる(`RuntimeLaunchConfig` が
    `--launch=<id> --purpose=editor` を付ける)。
  - 全ターゲットから受けるもの = `OnTarget<T>`(ログ・通知・PlayState・コンソール応答・キャプチャ応答)。ログの Source は
    編集ビューポート=`Runtime`、それ以外=`Runtime:<名前>`。
  - 操作対象 = `ActiveTarget`(null=編集ビューポート)/ 実際の宛先 = `OperationTarget`。`RegisterGameLaunch(slot)` の
    LaunchId で名乗った接続は自動で選ばれる。切断しても選択は保持(一覧に切断のまま残る)。
  - 最初のフレームが TargetHello でない接続は拒否(`FrameRejected`)。
- 宛先: コンソール入力(Output Log)・`console.exec`・`viewport.screenshot`(メイン)・Pause/Step → 操作対象。
  シーンペイン/アセットプレビューのキャプチャ・シーン同期・ギズモ・ピック・ビューポートのツールバー → 編集ビューポート固定。
- UI(`MainWindow.axaml` のシェルフ): 中央 `[▶][▾][⏸][⏭]`(▾ = DropDownButton・「Standalone Game で起動」)、
  右は他のランタイムがあるときだけ `操作対象 [● 名前 ▾]`(`MainWindowViewModel.RuntimeTargets.cs`)。
  同じ起動はコマンド `Play.LaunchStandalone`(外部実行可=`zen command invoke`)からも呼べる。
- ランタイム側: シーン(SceneSync のスナップショット)の受信を Play 開始の条件にするのは編集ビューポート
  (`EditorLinkSubsystem::ReceivesSceneFromEditor` = purpose editor)だけ。ゲーム実行が待つと永久に Play が始まらない
  (エディタは編集ビューポートにしかシーンを流さない)。
- Standalone Game(`StandaloneLaunchService`): 保存済みのアクティブなレベルを `zen cook <level> --runtime --closure`
  (子プロセス。zen.exe はエディタと同じフォルダか dev レイアウトから探す。cook 用ツールの構成は `--cook-tools-config` でエディタと同じものを渡す)で cooked にしてから
  `Zen-Entry --project --level --play --editorlink --launch --purpose=game --instance-name=<枠>` を起動。枠は
  Standalone / Standalone-2 …(接続中と重ならない最小。空白なし=引数を引用できないため)。起動したゲームは
  エディタの寿命に縛らない。未保存の変更は反映されない(警告トースト)。

### 段階 0 の実装メモ

- C#: `RuntimeChannel.Port` 既定 0・`Start()` は `bool` を返し理由を `StartError` に残す。
  `RuntimeLaunchConfig.BuildArguments/Apply` が `editorLinkPort`(=`BoundPort`)を受け、>0 のとき `--editorlink=<port>` を付ける
  (起動時・`Viewport.Restart` の両方が同じ経路)。listen 失敗は `App.axaml.cs` でエラーログ+トースト。
- C++: `EditorLinkSubsystem::Initialize` が `--editorlink=<port>` を読んで接続。未指定なら Info ログを出して接続しない。
- 挙動変更: **手で起動した `Zen-Entry` は、起動中のエディタへ自動では繋がらなくなった**(以前は 51234 へ繋ぎに行っていた=混線の原因)。
  繋ぎたい場合は段階 3 まで `--editorlink=<エディタのポート>` を手で渡す。
