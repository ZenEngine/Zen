# Undo / Redo の構成

履歴の仕組みと、Zen の編集対象を変更する処理を分ける。

| 所有する責務 | 場所 |
| --- | --- |
| 操作の履歴、Undo / Redo、グループ、取り消し可能なトランザクション、変更の統合、保存地点 | `ZenEditor.UndoRedo` |
| 値スロットの読み書き、複数対象の個別スナップショット、ドラッグ中の値編集 | `ZenEditor.Reflection.PropertyEditSession` |
| エンティティの生成・削除・親変更、索引維持、シーンの通知 | `ZenEditor.Core.Assets.EntityDocument` |
| 操作の開始・確定・キャンセル、画面表示 | `PropertyHandle` と各エディタ |

`ZenEditor.UndoRedo.csproj` は他の Zen プロジェクト、Avalonia、DI コンテナ、NuGet パッケージに依存しない。履歴だけのテストは `ZenEditor.UndoRedo.Tests` で実行できる。既存の `IUndoService` / `UndoService` は削除し、利用箇所を `IUndoRedo` / `UndoRedoHistory` に移行した。

## 新しい編集処理

通常の編集は `IUndoChange` を作り、`Execute` で適用して記録する。適用済みの外部変更だけを登録する必要がある場合は `Record` を使う。既存の `Push(label, undo, redo)` も適用済み変更の互換 API として残している。

操作をキャンセルできる場合は `BeginTransaction` を使い、成功した場合だけ `Commit` する。未確定のまま破棄すると逆順に戻す。ドラッグには `BeginTransaction(label, coalesce: true)` を使い、連続する同じ値の変更を統合する。子トランザクションを含む操作でも、最も外側の確定が一つの Undo になる。

`BeginScope` / `BeginBatch` は従来の「グループ化」の契約を維持しており、例外で抜けても記録済み変更を確定する。キャンセルが必要な新規実装で、この API とトランザクションを混同しない。

`PropertyEditSession` は UI を必要とせず、値の適用直後に記録し、その後に通知する。`PropertyHandle` はこれに委譲する。配列の追加・削除・並べ替えも変更前の配列を保全して記録する。値の格納先は履歴を保持している間、同じ論理対象を解決できなければならない。現行シーンは削除後の Undo でも同じ Entity / Component を復元する。今後インスタンスを再生成するなら、スロットを ID から解決する実装に変更する。

## 通知と失敗

`IUndoChange.Undo/Redo` はモデル変更を担当する。画面やランタイムへの通知は `IUndoChangeNotification` に分け、履歴記録後、Undo / Redo では一操作全体の復元とカーソル更新後に送る。`Completed` は操作の確定を通知し、ドラッグの各更新通知とは用途を分ける。通知の中から新しい履歴操作を始めることはできない。

通知の例外は履歴の失敗と分け、他の購読者にも通知を続ける。`ObserverFailed` と件数を制限した `ObserverErrors` で確認でき、DI の共有履歴では既存ログへ出力する。独立した履歴を作るホストも必要に応じて `ObserverFailed` を接続する。

変更処理自体が例外を投げた場合、任意のコールバックを安全に復旧できる保証はない。履歴を `IsFaulted` にして後続操作を止め、既存の履歴とカーソルを保持する。ホストがモデルを再読込・修復した後で `Clear` する。メタデータの取得や変更の統合は、副作用のない、例外を投げない処理として実装する。

通知の変更一覧は、最終モデルを読み直すための情報であり、永続化済みのコマンド列やネットワークでそのまま再生できる差分ではない。

## 保存状態と履歴の寿命

ライブラリは履歴の位置と保存内容の世代を別々に追跡する。選択変更は `AffectsContent = false` として記録され、`IsDirty` を変えない。非同期保存では、シリアライズ対象を確定した時点で `CaptureSavePoint` し、書込成功後にそのトークンで `MarkSaved` する。保存待ちの間に追加編集しても、その編集が保存済みになることを防げる。

今回、既存の `AssetSession` は従来の保守的な dirty フラグを維持する。シーンは保存後の構造変更の Undo / Redo でも dirty になるが、保存地点まで戻っただけで自動的に clean にはならない。非同期保存への保存トークンの接続も、この移行では行っていない。

シーンと Material / Texture / Terrain / Mesh / Settings は現在も DI の共有履歴を使用する。シーン切替では、その共有履歴をクリアして前のシーンへの操作を防ぐため、これらの共有履歴もクリアされる。同じシーンの Save As は履歴を維持する。Prefab / MaterialInstance / DataTable / Sequence / PropertyMatrix の独立した履歴は影響を受けない。

各編集セッションへの履歴の完全な分離、フォーカス中の履歴へのショートカットの振り分け、各 AssetSession と保存トークンの接続は、次の段階で一緒に行う。共有履歴全体の `IsDirty` をシーンに直接接続すると、別アセットの編集までシーンの未保存状態に混ざるため、その接続は行わない。

## 検証

`dotnet test ZenEditor.UndoRedo.Tests/ZenEditor.UndoRedo.Tests.csproj` で独立ライブラリを検証する。`dotnet test ZenEditor.Tests/ZenEditor.Tests.csproj` で既存エディタとの統合を検証する。新しい回帰テストにはトランザクションのキャンセル、Redo 分岐の維持、ドラッグの統合、通知失敗、シーン切替、削除・復元後のプロパティ Undo、編集対象を保持した通知を含める。
