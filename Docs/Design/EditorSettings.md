# エディタとプロジェクトの設定(置き場の 2 本の軸)

状態: 実装済み(2026-09-30。Codex 設計レビュー 2 巡)。テスト = `SettingsUsageRulesTests` / `SettingsCatalogTests` / UITests `TerrainPanelVisibilityAndSettingsTests` / `RestartNoticeTests`。実機での目視確認はまだ。

## 0. なぜ変えるか

今の Zen は設定の置き場を **1 本の軸**(保存先の種類 `SettingsFileType`)だけで決めている:
`PerProject` = 「Game Settings」の窓、それ以外 = 「Editor Settings」の窓(`SettingsCatalog.ScopeOf`)。

このため次のことが起きた(2026-09-30 のユーザー指摘):
- **「共有するがエディタ / cook だけが使う」設定の置き場が無い**。地形の属性表(`TerrainAttributeSettings`。cook が地形を作るときに
  読む・ランタイムには入らない)は共有が必要なので `PerProject` にしたが、窓の名前が「Game Settings」なので「ランタイムに入る」と読める。
- **「ランタイムに入るか」はコードの約束だけ**。実際にランタイムへ焼くのは `ProjectSettingsCook` が決め打ちで選んだ
  `GameProjectSettings` と `CollisionProjectSettings` だけで、設定クラスの側に宣言が無い。

## 1. 他のエンジン(代表的な構成。記憶ベース + 公開 API 資料の範囲。ソースは参照していない)

下の表は**よくある使われ方**で、両エンジンの API の契約ではない(UE は `UDeveloperSettings::GetContainerName()` で窓を選べる、Unity の
`SettingsScope` は表示先の指定で、永続化は `ScriptableSingleton` + `FilePathAttribute` 等で別に決まる)。Zen はここから
**「窓 = 共有の範囲、窓の中の見出し = 使い道」** という規則だけを採る(§2 以降は Zen の設計判断)。

| | Unity | UE |
|---|---|---|
| 個人の窓 | **Preferences**(EditorPrefs。マシン・ユーザー単位 = 全プロジェクト共通) | **Editor Preferences**(`EditorPerProjectUserSettings.ini` 等) |
| 共有の窓 | **Project Settings**(`ProjectSettings/*.asset`。VCS に入る) | **Project Settings**(`Config/Default*.ini`) |
| 共有の窓の中身 | ランタイムに入るもの(Player / Physics / Graphics / Quality / Tags and Layers …)と、エディタだけのもの(Editor / Version Control / Package Manager …)が**同居** | `DefaultGame.ini` / `DefaultEngine.ini`(ランタイム)と `DefaultEditor.ini`(エディタだけ)が**同居**。カテゴリで分かれる |
| 個人・プロジェクト単位の状態 | `UserSettings/`(VCS に入れない。窓は無い) | `Saved/Config/…/EditorPerProjectUserSettings.ini` |
| ページを足す口 | `SettingsProvider` の `SettingsScope.User / Project` = **窓を決める** | `UDeveloperSettings` の `config=` / `defaultconfig` = **ファイルを決める**(= 窓も決まる) |

共通する考え方:
1. **窓は「誰と共有するか」で決まる**(個人 / プロジェクト共有)。
2. **「誰が読むか」(エディタだけ / ビルド / ランタイム)は共有の窓の中のカテゴリ**。ランタイムに入るかは窓ではなく、ビルドがその設定を読むかで決まる。

## 2. Zen の 2 本の軸

### 軸 A: 誰と共有するか(保存先と読み取りの層 = `SettingsFileType`。既存)

| 値 | 保存先 | 窓 |
|---|---|---|
| `PerUser` | `<Project>/Saved/UserEditor.toml`(VCS に入れない。**実態は個人・プロジェクト単位** = Unity の `UserSettings/`、UE の `EditorPerProjectUserSettings`) | **Editor Preferences** |
| `PerProject` | `<Project>/Config/<FileName>.toml`(VCS に入る。チームで共有) | **Project Settings** |
| `Editor` | 既定層 `Engine/EngineEditor.toml`(読み取り専用)。書き込み先は今の実装では `PerUser` と同じファイル | Editor Preferences |

- **全プロジェクト共通の個人設定(Unity の EditorPrefs)は今は無い**(`PerUser` はプロジェクトごと)。今回は足さない(§6)。
- `Editor` の意味はこの文書で上の表のとおりに確定する(書き込み先は変えない)。
- **読み取りの層**(実効値の組み方):
  - `PerUser` / `Editor` = C# の既定値 ← 既定層(`<Engine>/EngineEditor.toml` ← `<Project>/Config/ProjectEditor.toml`)← 個人の層(`UserEditor.toml`)。
  - `PerProject` = C# の既定値 ← `<Project>/Config/<FileName>.toml` **だけ**。既定層は読まない。理由: 共有の設定は cook(CLI)と
    地形の読み口(`TerrainAttributes`)も読むが、それらは既定層を渡さない。窓(エディタ)だけが既定層の値を使うと、エディタと cook で
    実効値が食い違う。読み口を 1 つ(`ConfigService` のこの規則)にそろえる。今は既定層のファイルがどこにも無いので、挙動は変わらない。
  - 例外: `ConfigService` に `projectConfigDir` を渡さない場合(プロジェクト無しのツール・一部のテスト)は、`PerProject` も書き込み先が個人の層になり、
    既定層も読む(既存の `GameSettingsDeliveryTests.ProjectSettings_WithoutProjectDir_FallBackToUserLayer`)。エディタ(App)と CLI の cook は必ず渡す。

### 軸 B: 何のための設定か(新設 `[SettingsUsage(...)]`)

境界は「どのプロセスが読むか」ではなく **「配布するゲームの一部か、制作のためのものか」**。エディタのランタイム(ビューポート)へ
送る設定でも、制作・プレビューのためなら `Authoring`(例: プレビュー環境・ランタイムの起動引数は埋め込みランタイムへ送られるが制作用)。

| 値 | 意味 | 例 |
|---|---|---|
| `Authoring` | 制作・プレビューのため(配布物にも cook の産物にも影響しない) | 配色・プレビュー環境・ランタイム exe と起動引数・コンテンツブラウザの表示 |
| `Cook` | cook が読み、**産物が変わる**。配布するゲームが設定として読むものではない | 地形の属性表(地形の Field の計画) |
| `Game` | **配布するゲームの設定**(cook が `ProjectSettingsProduct` へ焼き、スタンドアロンが読む。PIE へはエディタが送る) | Game(既定の Experience / GameRules)・Collision |

- 「ゲームの設定だがエディタから送るだけで焼かない」は認めない(スタンドアロンで値が消える)。`Game` は必ず焼く。

- 属性 = `SettingsUsageAttribute(SettingsUsage usage)`(`ZenEditor.Settings`)。**`PerProject` の設定クラスには必須**
  (テストで強制。宣言の無い共有設定は置き場と焼き先が決まらない)。`PerUser` / `Editor` は省略時 `Authoring`。
- `PerUser` / `Editor` で `Cook` / `Game` を宣言するのは**禁止**(個人設定で cook やゲームの結果が人によって変わる)。テストで強制。
- `Game` の設定は **`ProjectSettingsCook` が焼くものと一致させる**。焼き先(C++ の product)は型ごとに手で書く必要があるので自動化はしない。
  - 焼く経路を 1 本にする: CLI の `CookHandler` が型ごとに `Load` して引数で渡す今の形をやめ、`ProjectSettingsCook.WriteFromConfig(IConfigService, dir)`
    (設定サービスから `Game` の型を読んで焼く)を唯一の入口にする。`ProjectSettingsCook.BakedTypes` はこの関数が読む型の一覧。
  - テスト 1(宣言の整合): `Game` を宣言した型の集合 == `BakedTypes`。探す範囲は `[SettingsFile]` を持つ**全エディタアセンブリの型**
    (窓に出ないものも含む。今のカタログのテストは App と ScriptData だけ)。検査の対象は `[SettingsFile]` / `ISettingsUIProvider` /
    `[SettingsUsage]` の**どれか**を持つ型で、保存先は属性の有無に関わらず実効値(属性なし = `PerUser`)で判定する。
  - テスト 2(実際に焼く): 既定と違う値を書いた `Game.toml` / `Collision.toml` を一時ディレクトリに置き、`WriteFromConfig` → 産物を読み戻して値が
    入っていること(CLI が型を渡し忘れる類の退行を捕まえる)。
- `Cook` の設定を読む cooker は、その設定ファイルを**依存として記録する**(変えたら再 cook)。これは cooker ごとの約束(今は地形だけ =
  `TerrainCooker.WriteFieldPlan`)。自動検出はしない(§6)。

## 3. 窓

| 窓 | コマンド | 中身 |
|---|---|---|
| **Editor Preferences** | `Editor.Preferences`(旧 `Editor.Settings`)、メニュー Edit › Editor Preferences… | `PerUser` / `Editor` のページ |
| **Project Settings** | `Project.Settings`(旧 `Game.Settings`)、メニュー Edit › Project Settings… | `PerProject` のページ。左ナビを**使い道ごとの見出し**で分ける: 「ゲーム」= `Game` / 「制作・cook」= `Cook`(と、将来の共有の `Authoring`) |

- `SettingsScope` の値も `Editor` / `Game` → `Editor` / `Project` に改名する(`SettingsCatalog.ScopeOf` は軸 A だけで決める = 今と同じ)。
- 左ナビの見出しは `SettingsUsage` から決める(ページごとに `SettingsCategory` を書かせない。今の `SettingsCategory => "Project"` は削除)。
- ヘッダのサブタイトルに**保存先のファイル**を出す(`ConfigService.WritableFileOf`)。フッタの固定文言「UserEditor.toml に保存されます」は
  共有のページでは誤りなので、ページの保存先を出す形に直す。
- 旧コマンド id(`Editor.Settings` / `Game.Settings`)は残さない(互換を持たない)。既定のキーマップには登録が無い(確認済み)。
  **文字列で呼んでいる所を全部直す**: `ProfilingContribution`(Tracy の起動失敗通知の「設定を開く」= `Editor.Settings` → **`Editor.Preferences`**。
  直すのは個人設定の `RuntimeSettings` のため)、`TerrainToolPanelViewModel.OpenAttributeSettings`(`Game.Settings` → **`Project.Settings`**)。外部拡張や利用者独自のキー割り当てが旧 id を呼んでいれば効かなくなる(破壊的変更として明記)。
  文書: `GameFramework.md` §3、`CollisionChannels.md`、`ProceduralLandscape.md` の「ゲーム設定」「Editor Settings の Game ページ」の記述。
  (`TypeReferenceSchemaTests` の `"Game.Settings"` は型名で別物 = 触らない)
- **ページを選んで開く**: 開く口(`SettingsView.Open`)に「最初に選ぶ型」を渡せるようにし、**窓が既に開いていても**そのページへ切り替える
  (今は既存のタブを前に出して終わる)。開いている窓の VM は窓の側(SettingsView)が範囲ごとに覚えておき、選択は VM の
  `SelectPage(Type)`。VM の振る舞いは UITests で確かめる(View から VM を掘る形のテストはしない)。
- 実装のコメントに製品比較を書かない(`CoreShellContribution` の「UE の … と同じ分け方」は機能の説明へ置き換える)。

## 4. 既存の設定の振り分け

| クラス | 軸 A | 軸 B | 窓 › 見出し |
|---|---|---|---|
| `EditorGeneralConfig` | PerUser | Authoring | Editor Preferences |
| `PreviewEnvironmentSettings`(埋め込みランタイムへ送るがプレビュー用) | PerUser | Authoring | Editor Preferences |
| `RuntimeSettings`(ランタイム exe・起動引数) | PerUser | Authoring | Editor Preferences |
| `ContentBrowserViewSettings`(窓に出ない) | PerUser | Authoring | — |
| `GameProjectSettings` | PerProject | Game | Project Settings › ゲーム |
| `CollisionProjectSettings` | PerProject | Game | Project Settings › ゲーム |
| `TerrainAttributeSettings` | PerProject | Cook | Project Settings › 制作・cook |

- Terrain パネルの「属性の定義…」は Project Settings を開いて**地形の属性のページを選んだ状態**にする(§3 のページを選んで開く口)。

## 5. テスト

- 全設定クラス(全エディタアセンブリで `[SettingsFile]` / `ISettingsUIProvider` / `[SettingsUsage]` のどれかを持つもの。保存先は実効値)について:
  `PerProject` なら `[SettingsUsage]` がある / `PerUser`・`Editor` は `Cook`・`Game` を宣言していない。属性なし + `Game` の負例を検査関数のテストに入れる。
- `Game` の集合 == `ProjectSettingsCook.BakedTypes`、および `WriteFromConfig` で焼いた産物に非既定値が入る(§2)。
- `PerProject` の読み取りが既定層を無視する(既定層に値を置いても実効値に出ない)。
- ページを選んで開く: 開いていない / 開いている(別ページ表示中)の両方で対象ページが選ばれる(VM)。呼び出し元の id:
  Tracy の通知 = `Editor.Preferences`、Terrain パネル = `Project.Settings`。
- 窓の振り分け(`SettingsCatalog.Discover(Editor / Project)`)と、Project Settings の見出しの並び(ゲーム → エディタ・cook)。
- 既存のテスト(`SettingsCatalogTests` / `RestartNoticeTests` の窓の見出し文字列 / `TerrainPanelVisibilityAndSettingsTests`)を新しい名前へ。

## 6. 範囲外・未決

- 全プロジェクト共通の個人設定(Unity の EditorPrefs に当たる層)。今の `PerUser` はプロジェクトごと。必要になったら `SettingsFileType` に足す。
- `Game` の設定を型から自動で焼く(C++ の product の定義が型ごとに要る)。
- `Cook` の設定の依存記録の自動化(cooker が設定を読んだら自動で依存になる仕組み)。
- 設定ウィンドウを開いている間に、op / CLI で同じ設定を書き換えると、ウィンドウ側の古い値で上書きされる(既存の挙動)。
