# Visual Studio 拡張(Zen Tools for Visual Studio)

C# スクリプトのデバッグを「IDE のボタン 1 つ」にするための Visual Studio 拡張(VSIX)。
置き場所は `Engine/Tools/VisualStudio/Zen.VisualStudio/`。ビルドは同じ場所の `Build.ps1`。

## 1. 何を解くか

- ゲームの C# スクリプトはエディタ本体ではなく、子プロセスのランタイム `Zen-Entry.exe`(ネイティブ exe が CoreCLR を in-process で
  ホスト)の中で動く。ブレークポイントを張るには、そのプロセスへ **.NET(CoreCLR)のエンジンを明示して** アタッチする必要がある。
  自動選択だとネイティブエンジンが選ばれ、C# のブレークが「シンボル未読み込み」のまま効かない。
- Unity の「Attach to Unity」はエンジン本体ではなく IDE 側のプラグイン(Visual Studio Tools for Unity・Rider の Unity サポート)が
  提供している体験で、Zen で同じ体験を出すには IDE 側の部品が要る。これがその VS 版。
- エディタの旧 `Tools > Attach C# Debugger (VS)` は別プロセスから DTE(VS のオートメーション)で同じことをしようとしていたが、
  `Process2.Attach2`(エンジン指定のアタッチ)は派生インターフェースにあり、VS 2017 以降は COM の登録が VS 専用の
  プライベートレジストリにあるため、別プロセスからは QueryInterface が通らない(`E_NOINTERFACE` / 名前解決は
  `DISP_E_UNKNOWNNAME`)。一度も成功していなかったので 2026-10-26 に廃止し、エディタの `Tools > Attach C# Debugger` は
  ランタイムへ `script.debugger`(`Debugger.Launch()` = Windows の JIT デバッガの選択ダイアログ)を送る形にした。VS の中(in-proc)で
  動くこの拡張なら `IVsDebugger4` でエンジンを明示して直接アタッチできる(§3)。

### 1.1 入口の使い分け

| 入口 | 仕組み | クリック数 | 依存 |
|---|---|---|---|
| VS: `Debug > Attach to Zen`(この拡張) | `IVsDebugger4.LaunchDebugTargets4` + .NET エンジン GUID | 1(複数ランタイムなら一覧) | 拡張のインストール |
| エディタ: `Tools > Attach C# Debugger` | ランタイムが `Debugger.Launch()` → JIT ダイアログで IDE を選ぶ | 2(ダイアログで VS を選ぶ) | 無し(VS が JIT デバッガとして登録されていること) |
| 手動 | VS の「プロセスにアタッチ」で `Zen-Entry.exe` を選び、コードの種類を「マネージド(.NET Core, .NET 5+)」にする | 多い | 無し |

エディタ側はトーストで拡張の存在と入れ方(`Build.ps1 -Install`)を案内する。外からは `zen command invoke Scripts.AttachDebugger`
(2026-10-26 確認: ランタイムのログに「managed デバッガの attach を要求します」が出て、vsjitdebugger の選択ダイアログが開く)。

## 2. 使い方

| 操作 | 内容 |
|---|---|
| `Debug > Attach to Zen`(コマンド名 `Debug.AttachToZen`) | 動いている Zen のランタイムへ .NET のエンジンでアタッチする。vsct に Ctrl+Alt+Z を定義しているが、実験インスタンスでは割り当てが確認できていない(未確認。Tools > Options > Keyboard で割り当て可) |
| ランタイムが 1 つ | そのままアタッチ |
| 複数 | 開いているソリューションが配下にあるプロジェクトのランタイム(`<Project>/Scripts/*.sln` を開いている VS はそのプロジェクト)を優先。それでも複数なら一覧から選ぶ |
| 既にアタッチ済み | ステータスバーに表示して何もしない |
| ランタイム無し | 「エディタか Standalone を先に起動」のメッセージ |

アタッチ後は `Samples/<Proj>/Scripts` のソースにブレークを張ればそこで止まる(`Game.dll` は Debug 構成のポータブル pdb 付きで
ビルドされ、ランタイムは pdb のバイトも一緒に読む。`ScriptHost.cs`)。ホットリロードで `Game.dll` が差し替わるとブレークは
新しいモジュールに付け直される(止まらなくなったら置き直す)。

起動シーケンス(`OnAddedToWorld` / 最初の `OnBegin`)に張るときは、エディタの設定 Runtime arguments に
`--waitManagedDebugger[=秒]` を書いてランタイムを再起動し、待っている間にこのコマンドでアタッチする。

## 3. 仕組み

- **ランタイムの発見**: プロセス名 `Zen-Entry.exe` を WMI(`Win32_Process`)で引き、起動引数の `--purpose=editor|game`・
  `--project=`・`--instance-name=`・`--level=`(`RuntimeTargets.md` の規約。エディタが渡している)から用途とプロジェクトを読む。
  ランタイム側に告知の仕組みは足さない。`--purpose` が無いときは `--embedded` = editor、`--level` = game。
- **アタッチ**: 拡張の正規 API `IVsDebugger4.LaunchDebugTargets4`(`DLO_AlreadyRunning`、PID、exe パス、エンジン GUID)。
  エンジンは `Debugger2.Transports["Default"].Engines` から ".NET Core" / "CoreCLR" を含むものを選び、その `ID`(GUID)を渡す
  (名前は版で揺れる。見つからなければ `Managed (.NET Core, .NET 5+)` = `{2E36F1D4-B23C-435D-AB41-18E608940038}`)。
  VS 18.7 で確認した罠: `guidLaunchDebugEngine` だけでは `0x89710080`(E_INVALIDARG)で、`pDebugEngines`(GUID 配列)と
  `DBGLAUNCH_WaitForAttachComplete` を渡すと通る。DTE の `Process2.Attach2(<engine>)` は in-proc でも `0x8971001E` で失敗したので
  フォールバックに置くだけ。失敗は各段を ActivityLog(`devenv /log <file>`)に残し、最後の例外をメッセージボックスに出す。
- **パッケージ**: `AsyncPackage`、自動ロードなし(コマンドを押したときだけ読み込む = VS の起動を遅くしない)。
  コマンド表は `ZenCommands.vsct`(Debug メニューに独自グループを 1 つ)。
- **対応 VS**: 17(2022)と 18(2026)。18 でも in-proc 拡張は .NET Framework なので `net472`。SDK パッケージは 17.14
  (18 向けのビルドでもそのまま使える。`Microsoft.VisualStudio.SDK` 17.14 / `Microsoft.VSSDK.BuildTools` 17.14)。

## 4. ビルド・配置

```
.\Engine\Tools\VisualStudio\Zen.VisualStudio\Build.ps1                 # bin\Release\Zen.VisualStudio.vsix
.\Engine\Tools\VisualStudio\Zen.VisualStudio\Build.ps1 -Deploy         # 実験インスタンス(devenv /rootsuffix Exp)へ配置(開発用)
.\Engine\Tools\VisualStudio\Zen.VisualStudio\Build.ps1 -Install        # VSIXInstaller で通常の VS へ(VS を閉じてから)
```

- VSIX の作成タスクは .NET Framework の MSBuild でしか動かないので、`dotnet build` ではなく VS 同梱の `MSBuild.exe` を
  vswhere で探して呼ぶ。VS の「拡張機能開発」ワークロードは不要(NuGet の BuildTools に入っている)。
- 出力の `bin/` `obj/` は .gitignore の対象。VSIX は配布物としてコミットしない。

## 5. 検証

- 自動テストは無い(VS の中でしか動かない)。確かめ方: `-Deploy` で実験インスタンスへ入れ、エディタを起動した状態で
  `devenv /rootsuffix Exp <Project>/Scripts/<Name>.Game.sln` を開き、`Debug > Attach to Zen` → ステータスバーに
  `Zen: attached (Managed (.NET Core, .NET 5+)) to Editor viewport - <Project> PID n` が出て、Scripts のブレークで止まる。
  外から確かめるときは DTE で `ExecuteCommand("Debug.AttachToZen")` → `Debugger.CurrentMode` が Run → `Breakpoints.Add` →
  `zen game reset --seed 1` + `game step 1` → `CurrentMode` が Break、`BreakpointLastHit` と `GetExpression` で確認する。
  **`devenv /log` は次の引数をログファイル名として食う**ので、sln と一緒に渡すときは必ず `/log <ファイル>` と明示する
  (省くと sln がログで上書きされる)。
- 2026-10-26(VS 18.7.11911 / SpeedSter): アタッチ → `ShardComponent.Frame`(`ShardComponent.cs:90`)のブレークで停止、
  `Position.Y` の評価まで確認。パッケージの読み込みは初回のコマンド実行時のみ(ActivityLog に Begin/End package load)。
- 実装の罠: SDK 形式の csproj では `Microsoft.VsSDK.targets` を SDK の targets の**後**に import しないと VSIX の出力名が空になる。
  VS はパッケージのリソースを `VSPackage`(`ResourceManager("VSPackage", assembly)`)で探すので、`VSPackage.resx` を
  `MergeWithCTO` / `ManifestResourceName=VSPackage` で埋め込まないとメニューが登録されない(コマンドが VS に現れない)。
  pkgdef に `CodeBase` を書くには `RegisterWithCodebase=true`。
- 引数の読み取り(`ZenRuntimeFinder.ApplyArguments` / `Tokenize`)は純粋な関数なので、必要になれば net472 の単体テストを足せる。

## 6. 今後

- 「Attach して Play」(Rider の Unity サポート相当): エディタの Operations(`zen game ...` / `PlayModeService`)を叩いて Play まで
  1 操作にする。
- ランタイム再起動後の自動再アタッチ(VS の `Debug.ReattachtoProcess` は PID が変わると効かない)。
- Rider / VS Code 向けの同等物。Rider はプラグイン、VS Code は `launch.json` のアタッチ構成を Scripts に生成する形。
- エディタ側の入口は §1.1 のとおり JIT 経由に置き換え済み(2026-10-26)。拡張が入っているかをエディタから検出して案内を出し分けるのは未着手。