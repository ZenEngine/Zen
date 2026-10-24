# メモリ分析(CPU ヒープ・GPU メモリ・プロセス全体)

状態: **設計(一部実装)**。2026-10-02 起草。
実装済み(2026-10-02): §3 のリーク追跡の既定無効化(Debug / Asan の `ZEN_MEMORY_TRACKING`。分割リスト 64 本・`std::shared_mutex`・
状態ロック・世代・`SetLeakTracking` / `ScopedLeakTracking`・`OnModuleUnloading`)、§3.1 の累積確保回数(`Snapshot::totalAllocations`)と
UI テストの移行、規約違反の修正(mimalloc の include・素の int・stderr)。**未実装**: §3 の構成別ヘッダ(全構成で旧ヘッダのまま)、
スレッドごとの区画カウンタ、タグ・スナップショット以降(§4〜)、ツールのホスト DLL の Release 構成。
関連: [VideoMemoryBudget.md](VideoMemoryBudget.md)(GPU の予算・内訳 §6 は実装済み)/ [Operations.md](Operations.md) /
[AgentOperations.md](AgentOperations.md) / [GameVerificationLoop.md](GameVerificationLoop.md) / [RenderCheck.md](RenderCheck.md)

## 0. 目的と原則

- **人も AI も同じ中身を見る**。計測結果の真実は 1 つ(スナップショット)。見せ方(エディタの窓・Tracy・CLI の JSON)だけを分ける。
  片方にしか無い情報を作らない。
- **「誰の分か」と「何を変えれば減るか」まで出す**。合計値だけでは人も AI も手を打てない。
- **同じ条件で何度でも測れて、合否を機械で決められる**。最適化(人でも AI でも)は RenderCheck の予算・画質・性能のしきい値で判定する。
- **計測の仕組み自体を Retail に持ち込まない**。高い計測(連結リスト・呼び出し元・Tracy)は構成で外す。

## 1. 現状(2026-10-02 に確認したコード)

| 項目 | 現状 | 根拠 |
|---|---|---|
| CPU 確保の経路 | `operator new` → `zen::Memory::Allocate` → `Backend::Allocate`(Debug/Profile/Retail = `mi_malloc`、Asan = `malloc`) | `Memory.h` の `ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES`、`MemoryBackend.cpp`、`Zen.CommonTarget.sharpmake.cs` |
| 確保ごとの付加 | **全構成で** 約 80 バイトのヘッダ(magic・id・サイズ・整列・タグ・file/function/line・連結リスト)+ 整列の余り(最大 alignment-1) | `Memory.cpp` `AllocationHeader` |
| 同期 | **全構成で** 全確保・解放に、グローバルなスピンロック 1 本で守る連結リストの操作(直列区間)が加わる。mimalloc 本体の確保はロックの外(確保は `LinkAllocation` の前、解放は `UnlinkAllocation` の後)。**損失は実測済み(2026-10-02)**: Bistro の cold でメッシュ cook(Debug のホスト DLL がエディタ / `zen.exe` のプロセス内で並列に動く)のネイティブスレッド 27 本中 22 本がこのスピンロックで回っていた。同じメッシュが単体 0.58 s → 並列 15.7 s(別プロセス 12 本同時なら各 0.85 s)。このロックだけ外すと、詰まりは Debug STL のイテレータ検査ロック(`std::_Lockit`)へ移り合計は不変 = **ツールのホストを Release でも作る**ことと**リストを既定で無効にする**ことの両方が要る | `Memory.cpp` `Allocate` / `Deallocate`、EditorPerfMeasurement.md §8.1 |
| バイナリの構成 | Core は Debug = DLL(全モジュールの `new` が 1 つの Core に集まる)、Profile/Retail = 静的 Lib(ゲームは EXE 1 つに静的リンク)。**ツールのホスト DLL**(`Zen-MeshCookHost.dll` など)は Debug 構成だけが作られ、同じプロセスの Core DLL を共有する(エディタ / `zen.exe` のプロセスに P/Invoke で載る。ゲームとは別プロセス) | `Core.sharpmake.cs`、`Zen.CommonProject.sharpmake.cs`、`Zen.CommonTarget.sharpmake.cs`(`GetWin64HostToolTargets`)、`MeshCookHost.sharpmake.cs` |
| 整列確保 | `mi_malloc_aligned` を使わず、多めに確保して自前でずらす | `Memory.cpp` `Allocate` |
| 集計 | 全体の件数と要求バイト数のみ(`Snapshot`)。**タグ別は無い**。実使用量(`mi_usable_size`)ではない | `Memory.cpp` `CaptureSnapshot` |
| タグ | 固定 enum 12 種(番兵 `Count` を除く)。`ZEN_ALLOC` の明示呼び出しは 0 か所、`operator new` は全部 `Tag::Unknown` = **ほぼ全部 Unknown のはず**(実測は未) | grep(Jolt / meshoptimizer のフックが Physics / Mesh を付けるのみ) |
| リーク検査 API | `OutstandingAllocationsSince` は連結リストを走査して数える。`MemoryTest.cpp` と `FrameTempAllocatorTest.cpp`(スレッド終了時のリーク検査)が使う | `Memory.cpp`、CoreTests |
| Tracy | Debug と Profile(`IsProfilerEnabled` → `ZEN_PROFILE_ENABLED`、`TRACY_ON_DEMAND`)。`SetTraceHooks` はテストだけが使い、Tracy のメモリ表示に繋がっていない | `Zen.CommonProject.sharpmake.cs`、`MemoryTest.cpp` |
| Zen を通らない確保 | CRT の `malloc` を直接呼ぶもの(Slang/DXC、D3D ドライバ、CoreCLR、多くのサードパーティ)は mimalloc にも Zen の集計にも載らない | 構造上 |
| GPU | 用途別の内訳・上位 N 件・理論削減量(`Device::CollectVideoMemoryBreakdown`、`gpu.memory [N]`)と OS の予算/使用量 | VideoMemoryBudget.md §2・§6 |

## 2. 計測の 3 層

| 層 | 何を表すか | 出どころ |
|---|---|---|
| **論理** | 誰が使っているか。CPU = タグ別カウンタ(`mi_usable_size` で数えた実サイズ)、GPU = `VideoMemoryBreakdown` の割当量 | Zen のカウンタ / `VideoMemoryBreakdown` |
| **ヒープ** | 確保器が OS から取っている量(断片化・キャッシュ・ヘッダを含む) | **mimalloc 自身の統計**(同梱 3.5 の `mi_stats_get` の `committed` / `reserved` の現在値・ピーク。`mimalloc-stats.h`)/ D3D12MA のブロック量。同梱ビルドの統計レベルで committed が数えられているかは**未確認**(段 1 で確かめ、数えられていなければビルド設定を見直す) |
| **プロセス** | OS から見た全体 | `GetProcessMemoryInfo`(PrivateUsage・WorkingSet)/ `QueryVideoMemoryInfo`(LOCAL / NON_LOCAL の使用量と予算) |

- `mi_process_info` は名前に反して**プロセス全体の値**(Windows では commit・RSS がプロセスの値)なので、ヒープ層には使わない。
  使うならプロセス層の補助(ピークの取得)に限る。
- **CPU: プロセス − ヒープ = Zen の確保器の外**(ドライバ・Slang・CoreCLR・mapped の Upload など)。
  ここが大きいときだけ外部ツール(VMMap、WPR の Heap トレース + WPA)で掘る。その手順は §9 に書き、コードは書かない。
- **CPU: ヒープ − 論理 = 確保器の付加と断片化**。
- **GPU では引き算で「外部」と断定しない**。OS の使用量は常駐量(退避されていれば減る)、内訳は確保量で、量の意味が違う。
  両方を並べて出し、差は「説明できない差」として示すだけにする。
- 範囲: スナップショットは**1 つのプロセス**の値で、論理量とヒープ量は**そのプロセスの中の Zen の確保器のインスタンス 1 つ**の分
  (今の構成ではどの構成もプロセスにつき 1 つ)。将来、同じプロセスに Core を静的に抱えた DLL が載って確保器が 2 つになったら、
  それは「確保器の外」に入る(インスタンスごとの内訳が要るなら、そのときに足す)。
  別プロセス(エディタ・`zen.exe`・cook のホスト)の確保は、ゲームのスナップショットのどの層にも入らない。
- `mimalloc-redirect.dll` で CRT の `malloc` を丸ごと置き換えることは**しない**(ドライバ・CoreCLR を巻き込み、DLL のアンロード順の危険がある)。外の分は観測だけ。

## 3. 構成ごとの役割分担(Memory.cpp の整理)

| | Debug | Profile | Retail | Asan |
|---|---|---|---|---|
| 確保の本体 | `mi_malloc_aligned_at(H + size, align, H)`(H = ヘッダ長。返り値 + H が align に揃う)・解放は `mi_free(先頭)` | 同(H = 16) | `mi_malloc_aligned(size, align)`・`mi_free(ptr)` | 現行の方式のまま(`malloc` で多めに取り、ヘッダに元のポインタを持って `free`)。`_aligned_malloc` は使わない(`_aligned_free` との対応を持ち込まない) |
| ヘッダ | 現行の大きいもの(リーク表示・解放時の所有検査) | 16 バイト(タグ・要求サイズ) | **無し** | 現行 |
| 連結リスト+ロック | **△ 既定は無効**。有効にしたときだけつなぐ(テスト・`mem.leaks`。下の「リーク追跡の有効化」)。分割したリスト+眠るロック | × | × | △(Debug と同じ) |
| タグ別カウンタ | ○ | ○ | 合計だけ | ○ |
| Tracy への送出 | 接続中かつ `mem.trace 1` のときだけ | 同 | × | × |
| mimalloc / OS の値 | ○ | ○ | ○ | OS のみ |

- カウンタは**スレッドごとの区画**(固定数のスロットを `GetCurrentThreadId` のハッシュで選ぶ)に relaxed で加減算し、読むときに合算する。
  グローバルな atomic 1 つに全スレッドが当たる形にしない。
- Retail はヘッダが無いので `AllocationSize` は `mi_usable_size` を返し、「Zen が確保したものでないポインタ」の検査はできない
  (Debug / Asan の役目)。この差は §10 のテストで固定する。
- Profile のヘッダから現行の `file/function/line` を外す代わりに、呼び出し元は Tracy のコールスタックで取る。
- Tracy は Debug と Profile の両方に入っている(2026-10-02 決定・導入。`TRACY_ON_DEMAND` = GUI の接続中だけ計測)。
  ゾーンと plot は接続中なら常に送るが、**確保・解放のイベントは接続中でも既定で送らない**(1 回ごとのイベントと呼び出し元の取得が、
  確保の多い場面で目に見えて重いため)。CVar `mem.trace 1` で必要なときだけ有効にする。
- ヘッダの長さ H は align より小さいことがある(64 バイト整列に 16 バイトのヘッダ)。だから「ヘッダ+整列」は `_at` 版で
  **ユーザーのアドレスを揃える**。先頭を揃えてからヘッダを足す形にしない。既定整列(16)と過剰整列(64・4096)を全構成のテストで確かめる。
- **リーク追跡の有効化(Debug / Asan)**: ヘッダは常に付けるが、連結リストにつなぐのは**有効にしたときだけ**
  (`Memory::SetLeakTracking(true)`。テストの main / `mem.leaks start` / 起動引数 `--mem-leaks`)。
  理由: cook のホスト DLL は Debug 構成でしか作られず、エディタのプロセス内で並列に動く。リストを常時つなぐと、全確保が 1 本のロックに
  並ぶ(§1 の実測)。ゲームの Debug 実行も同じ形で遅くなっている可能性がある(未計測)。
  - リストは**ポインタのハッシュで分割**(例: 64 本)し、それぞれを**待機時に眠るロック**(SRWLock 等)で守る。空回りするスピンロックはやめる。
  - **同期の確定点**: 追跡の状態(有効か・世代)は**状態ロック**(読み書きロック)で守る。
    - 確保: 高速経路の「たぶん有効」フラグ(relaxed)が立っていれば、状態ロックを**共有**で取り、その中で状態を読み直してから
      分割リストへつなぐ(ロック順 = 状態ロック → 分割リストのロック)。つないだらヘッダに「つないだ」印と世代を書く。
    - 開始・停止: 状態ロックを**排他**で取って状態を変える。排他が取れた時点で、古い状態を読んだ処理中の登録は全部終わっている
      (停止の後に古い判断で登録される経路が無い)。
    - 解放: ヘッダの「つないだ」印(atomic)が立っていれば、その分割リストのロックを取り、**ロックの中で印を読み直して**、まだ立っていれば
      外して印を下ろす(状態に関係なく。停止中でも外す)。ロックの外で読んだ印だけを根拠に外さない。印の無いものは何もしない。
    - **「新しい確保をつなぐのを止める」(停止)「つないだものは外し続ける」「表を捨てる」を区別**する。表を捨てるのは参照カウントが 0 で、
      状態ロックを排他で持っている間だけ。捨てる側も**分割ごとにその分割リストのロックを取って**から、つながっている全ノードの印を下ろして
      リストを空にする = 印の変更は必ず分割リストのロックの中で起きる(解放側の読み直しと同じロックで同期する)。
      交差テスト: 解放側を「印を読んだ直後」で止めた状態で表を捨て、再開した解放がリストを壊さないこと。
  - **世代と確保 ID は役割が違う**: 世代 = 追跡セッションの識別(参照カウントが 0 → 1 になるときだけ進める。入れ子では進めない)。
    確保 ID = スナップショットの時点(現行どおり `id >= snapshot.nextAllocationId` で区切る)。`OutstandingAllocationsSince` は両方を使う:
    スナップショットの世代と今の世代が一致し、その間ずっと有効だったときだけ、時点以降の残数を返す。
  - **有効化を忘れた検査を 0 で通さない**: `Snapshot` に「取ったときの世代」(無効なら 0)を記録する。無効のときに取ったスナップショットや、
    間で停止・再開始をまたいだスナップショットで `OutstandingAllocationsSince` を呼んだら、0 を返さずに失敗する(assert。無人実行では
    非ゼロ終了)。故障注入: 「解放を省く」に加えて「有効化を外す」でもテストが落ちることを確かめる。有効化はテストごとに `ScopedLeakTracking` で張る(main で全体に張らない = 張り忘れたテストは abort で気付く)。
  - 開始・停止と、確保・解放が別スレッドで交差するテストを置く。境界(状態を読んだ直後・登録の直前)でスレッドを意図的に止めて結果を検査する
    (Codex 設計レビュー 2026-10-02 の指摘)。
  - **DLL のアンロード後のファイル名**: 記録のファイル名・関数名は確保した DLL の文字列を指している。`ModuleManager` が `FreeLibrary` の前に
    `Memory::OnModuleUnloading(画像の範囲)` を呼び、その範囲を指す記録の文字列を Core 所有の領域へ写す(アンロードは稀なのでリストを走査してよい)。
- **リーク検査 API は連結リストのある構成(Debug / Asan、`ZEN_MEMORY_TRACKING`)にだけ存在させる**。
  無い構成で 0 を返す互換関数は作らない(壊れても通るテストになる)。使う側のテストは `#if ZEN_MEMORY_TRACKING` で囲んでその構成でだけ
  コンパイルし、Profile/Retail には**件数の差分**(`CaptureSnapshot` の件数。スレッドごとのカウンタの合算)による代わりの検査を置く
  (他スレッドの確保が混ざらない単一スレッドのテストに限る)。わざと解放を省くと両方の検査が落ちることを確かめる。
- 性能の変化は変更前後で測る(Sponza の `stats.FramePhases`、確保の多いテスト)。

### 3.1 全構成で守る契約(作り直しで落とさない。Codex 設計レビュー 2026-10-02)
- **入口の補正は全構成で維持**: サイズ 0 → 1、2 のべき乗でない整列 → 切り上げ(mimalloc の整列確保は非 2 冪で失敗する)、
  サイズのあふれ検査、失敗時の `ReportOutOfMemory`(OOM ハンドラ)。バックエンドへ直接渡して既存の挙動(`MemoryTest` が検査)を壊さない。
- **Reallocate**: ヘッダのある構成(Debug / Profile / Asan)は現行どおり `Allocate` → コピー → `Deallocate`(統計・フック・リストの更新が
  通常の経路を通る)。Retail は `mi_realloc_aligned` を使ってよいが、カウンタは「旧の使用可能サイズを引く → 新を足す」を成功時だけ行い、
  失敗時は元のブロックの所有権を保つ(現行テストの契約)。利用者 = Physics(Jolt)・UiCore(FreeType)のフック。
- **トレースの解放イベントのタグ**: `TraceHooks::onFree` はタグを要る。ヘッダのある構成はヘッダから取る。Retail はトレース無し(§3 の表)。
  §11 のタグごとのヒープを採るなら、Retail も `mi_heap_of` からタグを引ける。確保と解放でタグが一致することをテストで確かめる。
- **カウンタの読み取り**: 区画のカウンタは atomic(relaxed)で加減算し、読む側も atomic で読む(普通の整数を他スレッドから読まない)。
  `CaptureSnapshot` の値は、他スレッドが確保中なら近似、静止時は厳密。区画は固定数なのでスレッドの登録・退役は無い
  (スレッドローカルの終了時処理の後に `FrameTempAllocator` のアリーナが解放する、といった寿命の問題が起きない)。
- **「確保しない」の検査には累積の確保回数を使う**: 今の UI テスト(`LayoutTest` / `SignalsTest`)は残数(確保 − 解放)の前後比較なので、
  「確保してすぐ解放」を足しても通る。`Snapshot` に**単調に増える確保回数**を足し、定常区間の検査はそれで行う。
  受け入れ条件: 定常処理に確保 + 即解放を挟むとテストが落ちる。
- **既存実装の規約違反を同時に直す**: `mimalloc.h` の include を `ZEN_THIRD_PARTY_INCLUDES_START/END` で囲む、素の `int`
  (`Memory.cpp` の OOM 表示・`FrameTempAllocator.cpp`)、標準エラーへの出力は `PlatformMisc::WriteToStdErr`(`Deallocate` の不正ポインタ・`DumpLeaks`)。
- **ツールのホスト DLL を Release 構成でも作る**(`CommonTarget.GetWin64HostToolTargets`。cook はそれを使う)。Debug STL のイテレータ検査ロックが
  並列 cook を直列化している(§1)。本書の範囲外のビルド構成の変更だが、§3 の効果を cook で得るには両方が要る。

## 4. タグ(スコープ式・登録制)

- **スレッドごとのタグのスタック**: `ZEN_MEMORY_SCOPE(Tags::Physics)`。`Allocate` はタグ未指定(Unknown)のとき、スタックの先頭を使う。
  これで素の `new` やコンテナの確保も、スコープの中なら正しいタグに入る。
- **ネイティブの TaskSystem**: 投入時に投げた側のタグを記録し、ワーカーでタスク関数を実行する間だけそのスコープを張る。
  引き継がないと、ワーカーで走る確保が全部 Unknown に落ちる。
- **C# の ZnTask** は実行モデルが違う(開始時にその場で `MoveNext`、再開は `ZnTaskScheduler.Run`。どちらもシミュレーションスレッド)。
  投入時に 1 回記録するのでは足りず、**開始・各再開・例外終了のたびに、記録したタグを張って戻す**必要がある。
  `ZnTaskScheduler` が既に `TaskScope` を保存・復元している箇所に、ネイティブのタグの保存・復元(interop で 1 回の呼び出し)を並べる。
- C# の GC ヒープの確保は Zen の確保器を通らないので、**タグでは数えない**(マネージドの量は §9 の `process.managed` で別に出す)。
  タグが付くのは、C# から呼んだネイティブ関数の中での確保だけ。
- タグは固定 enum から**登録制の階層**へ(`Renderer/Shadows` のような親子。プラグインも自分のタグを登録できる)。
  ID は小さな整数(カウンタ配列の添字)で、名前は登録表に 1 か所。
- 最初の目標: Sponza の定常状態で **Unknown を論理量の 10% 未満**にする。張る場所はサブシステムの Tick・ロード・cook・描画の入口
  (個々の `new` に付けて回らない)。

## 5. アセット単位の帰属(所有者の申告)

- ヒープの確保を 1 件ずつ辿って持ち主を推定するのではなく、**所有者が自分の量を申告する**。
  リソースの仕組みは「どのアセットが、どの GPU リソースと CPU 側のデータ(cooked のバルク・メッシュレット表など)を持っているか」を知っている。
- 申告の形: `MemoryOwnerRecord { ownerId, kind(Asset / System / Transient), name(アセットのパス・システム名), cpuBytes, gpuBytes, explain, levers[] }`。
  - `explain`: 量が何で決まるかを短い文で(例: `内部解像度 1278x684 × RGBA16F × 8 枚`)。エンジン側で作る。人にはツールチップ、AI には根拠として同じ文が届く。
  - `levers`: 減らすための手がかりを**実行できる形**で(`{ kind: "cvar", name: "r.RenderScale", candidates: [...] }`、
    `{ kind: "assetSetting", asset: "...", field: "MaxSize" }`)。
- GPU 側は既存の `VideoMemoryBreakdown` の項目に所有者 ID を付ける(名前は既に持っている)。
- 申告は「確保した量」であり、物理的に載っている量ではない(GPU は OS が退避しうる。VideoMemoryBudget.md §6.1 と同じ注意)。

### 5.1 数え方の約束(二重計上をしない)

- **合計の真実は確保単位で 1 回だけ数えたもの**: CPU = タグ別カウンタの合計、GPU = `VideoMemoryBreakdown` の割当量
  (エイリアス用ヒープの Placed テクスチャを除く既存の規則のまま)。
- **タグと所有者は別の切り口の内訳**であって、足し合わせない。所有者の申告の合計は論理合計と一致しなくてよい
  (申告の無い確保がある・共有がある)。スナップショットには「所有者で説明できた割合」を出す。
- 共有: 複数の所有者が使うリソース(共有のマテリアルが参照するテクスチャ等)は、**主所有者 1 つに量を数え**、他は参照として
  `sharedBy[]` に持つ(量は数えない)。主所有者はリソースを作った側。
- 階層タグ: 各タグに**自分だけの量(exclusive)と子を含む量(inclusive)**の両方を出す。合計は根の inclusive。
- Unknown の割合 = Unknown タグの exclusive ÷ CPU の論理合計。

## 6. スナップショット(唯一の中身)

- 形式: 普通の `.json`(独自拡張子は作らない)。先頭に `schema: "zen.memsnap/1"` を持ち、読む側はこれでスナップショットと判定する。値は**生の値だけ**(バイト数・ID・パス)。「7.5 MB」のような整形はしない。
- 中身:
  - `context`: 構成・ビルド番号・レベル・解像度・フレーム番号・シナリオ名・時刻
  - `process`(§2 プロセス層)、`heap`(mimalloc・D3D12MA)、`tags`(タグの階層ごとの件数・バイト数)、
    `owners`(§5)、`gpu`(`VideoMemoryBreakdown` の全部)
  - `findings`: 見積もりと無駄の候補(§8)
- 作るのは **C++ ランタイムの 1 か所**(`MemorySnapshotBuilder`)。エディタも CLI も RenderCheck も、ここで作ったものを受け取るだけ。
- 比較(`diff`)と絞り込み(`query`)は**ファイルに対する純粋な処理**で、実行中のエンジンを要らない
  (QA の機械や Retail で取ったファイルを、後から人も AI も読める)。

## 7. 入口(Operations は「外からの窓口」であって真実ではない)

Operations はエディタ側の C# にあり、ランタイムへはエディタとの接続(`--editorlink` → `RuntimeOperationSubsystem`)を通してしか届かない。
PIE とエディタから起動したスタンドアロンは接続しているので届くが、**エディタに繋がっていないスタンドアロン(Retail を含む)と
P0 のヘッドレス**には実行中の RPC が無い(GameVerificationLoop.md §7.1・§7.2)。したがって:

| 層 | 何 | エディタ無しで動くか |
|---|---|---|
| 真実 | C++ の `MemorySnapshotBuilder` とスキーマ | ○ |
| ランタイムの入口 | コンソール `mem.snapshot [path]` / `mem.summary` / `mem.tags`、起動引数 `--mem-snapshot-at=<tick>[,<tick>...] --mem-snapshot-dir=...`、RenderCheck のシナリオ、Tracy | ○(Retail はコンソール+ファイルのみ) |
| 外からの窓口 | Operations: `memory.snapshot`(Target=Runtime。`RuntimeOperationSubsystem` から同じ Builder を呼ぶ)/ `memory.summary` / `memory.diff` / `memory.query`(Target=Headless。ファイルを読むだけ) | `diff` / `query` は ○、`snapshot` は接続中のみ |
| 人の窓 | エディタのメモリ窓(VM は Operations を呼ぶ。スナップショットのファイルも開ける) | — |

- スナップショットを読む C# のライブラリ(スキーマの型・diff・query)は 1 つにし、`zen.exe` のハンドラとエディタの VM が共有する。
- `memory.summary` は最初に返す要約: 3 層の合計・予算に対する割合・上位 10 件・`findings` の上位・前回との差。
  詳細は `memory.query` で取りに行く(呼び出し元の全ダンプを既定で返さない = AI の文脈を食い潰さない)。

## 8. 見積もりと無駄の検出(findings)

エンジン側で計算し、効果の大きい順に `findings` に入れる。それぞれ `estimatedSavingBytes`・`explain`・`levers` を持つ。

- 見積もり: 最も細かい mip を省く(既存)/ 形式を落とす(RGBA16F → R11G11B10 等、形式の互換が取れるものだけ)/
  解像度に比例するものの一覧と `r.RenderScale` を変えたときの量
- 無駄: 確保したのに N フレームの間一度も読まれていない GPU リソース(RenderGraph とバインダの参照から)/
  中身のハッシュが同じアセットの重複 / ピークと定常の差 / ヒープ − 論理の比(断片化)/
  RenderGraph の寿命が重ならないのにエイリアスされていないトランジェント

## 9. 外部ツールでの深掘り(手順のみ)

- Zen の確保器の外が大きい: VMMap で種別を見る → WPR(Heap トレース、対象プロセス指定)+ WPA で呼び出し元を追う。
- GPU の退避: WPA の D3D Residency(VidMmGlobalAlloc)/ GPUView の Object Viewer(VideoMemoryBudget.md §4)。
  RenderCheck の合否に組み込みたくなったら、ETW を別 exe で集計する(DxTimingCaptureLibrary は候補。管理者権限の要否を先に確認)。
- C# のマネージドヒープ: `GC.GetGCMemoryInfo` の値をスナップショットの `process.managed` に入れる。詳しくは `dotnet-gcdump`。

## 10. 合否と回帰(RenderCheck)

- シナリオにメモリ予算を持たせる(`memoryBudget: { processPrivateBytes, heapCommitBytes, gpuLocalBytes, unknownTagRatio }`)。
  定常に入った後(ウォームアップの後)の値で判定する。超過は失敗。
- 予算の更新・緩和は他のしきい値と同じくユーザーの承認が要る(AGENTS.md §2)。
- 実験(人のボタンでも AI の `workspace.*` でも同じ): 変更 → シナリオ → メモリ・GPU 時間・画像差分の 3 つで基準と比べる。
  画質や性能のしきい値を割ったら失敗(「画質を壊して減らした」を通さない)。
- テスト: タグ別カウンタの加減算の一致、スコープとタスクへの引き継ぎ、Retail 相当でヘッダが無いこと、スナップショットのスキーマ往復、
  diff の既知入力→既知出力。**わざとタグを外す / 引き継ぎを切ると落ちる**ことを確かめる。

## 11. 段階と未決

| 段 | 中身 |
|---|---|
| 1 | Memory.cpp の構成別の整理(§3)+ タグ別カウンタ + mimalloc/OS の値 + `mem.summary` / `mem.tags` + 前後の性能計測 |
| 2 | スコープ式タグ・登録制・タスクへの引き継ぎ(§4)。Unknown 10% 未満 |
| 3 | スナップショットと Builder(§6)・コンソール/起動引数・Operations 4 種・C# の読み取りライブラリ(§7) |
| 4 | 所有者の申告(§5)と findings(§8) |
| 5 | エディタのメモリ窓(概要・treemap・比較・削減候補。手がかりのボタン) |
| 6 | RenderCheck のメモリ予算と実験(§10) |

未決:
- ヘッダが無い Retail で、タグ別の内訳を取りたくなった場合の手段。
  **候補(2026-10-02 追記): タグごとの mimalloc ヒープ**。「`mi_heap` はスレッドに属する」は旧版の制約で、同梱の mimalloc 3.5.1 では
  ヒープを複数スレッドで共有でき(内部にスレッドごとの `theap` を持つ。`mimalloc.h` のヒープの節)、`mi_heap_of(p)` でポインタの
  所属ヒープを引ける。タグごとにヒープを作り、確保はタグのヒープから(`mi_heap_malloc_aligned`)、解放時は `mi_heap_of` → タグの番号
  (タグ数ぶんの固定表)で区画のタグ別カウンタを減らす。**ポインタ → タグの表もヘッダも要らない**ので、Retail でも常時有効にできる見込み。
  - 守ること: タグのヒープと対応表は**プロセス終了まで削除しない**(`mi_heap_delete` は生きているブロックを main heap へ移すので、
    以後の解放でタグが引けなくなる。`mi_heap_destroy` は生きているブロックごと解放する)。途中で有効にする方式は採らない(起動時に決める)。
  - 未確認・要計測: `mi_heap_of` と別ヒープからの確保の速度、ヒープを分けることによる断片化・解放済みページの保持。
    試作して現行と比べ、許容できなければ採らない。
  - `mi_heap_of` が代わりになるのは**タグの識別だけ**で、要求サイズは代わりにならない。Profile の 16 バイトヘッダは要求サイズ
    (`AllocationSize` と Reallocate の現行契約)のために残す。ヘッダを無くすなら、Profile も「使用可能サイズを返す」契約へ変える必要があり、
    その影響(`MemoryTest` の期待値・Reallocate の扱い)とあわせて決める。

変更履歴:
- 2026-10-02: 別に起草した `MemoryTracking.md`(確保経路の作り直し案)を本書へ統合して削除。統合した内容 = §1 の実測、
  §3 の Debug のリスト既定無効と分割ロック・リーク追跡の有効化の契約、§3.1、§11 のタグごとのヒープ。Codex 設計レビューの指摘を反映。
