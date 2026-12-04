# ビデオメモリ予算(VRAM オーバーコミット対策)

参考: Gauthier Viau「DX12 Memory Management in Snowdrop on PC」(GDC 2024)。

## 1. 問題

Windows の VidMM は、プロセスが OS の予算を超えて VRAM を確保するとメモリをシステムメモリへ退避(demotion)する。
退避されたリソースを GPU は PCIe 越しに読み書きするので、フレーム時間が桁違いに伸びる
(Zen の実例: 巨大窓の最大化で GPU 4.6 ms → 330 ms)。大きい連続ブロックほど VRAM に置き場所が見つからず、
退避と再配置の往復が長引く。

## 2. 契約

| 項目 | 実装 |
|---|---|
| 予算の真実 | OS(`IDXGIAdapter3::QueryVideoMemoryInfo` LOCAL)。`Device::GetVideoMemoryStatus()` が BeginFrame で確定した値を返す。Null デバイスは不明(budgetBytes = 0)= 反応する側は何もしない |
| 予算変更 | `RegisterVideoMemoryBudgetChangeNotificationEvent`。通知が来たフレームは DXGI を直接照会し `budgetChangeCount` を進める |
| 常駐優先度 | `rhi::ResidencyPriority`。**GPU が毎フレーム書くメモリは High**: RenderGraph のトランジェントヒープ(`CreateHeap(size, High)`)と、D3D12MA 経由の RT/DSV/UAV テクスチャ(High のカスタムプール `GpuWrittenTextures`)。Tier2 の用途フラグ無しヒープは OS から中身が見えず Normal 扱いになるため明示する。読み取り専用テクスチャ・バッファは既定プール(Normal) |
| RenderGraph ヒープの回収 | `RenderGraphResourcePool`(持ち主は `RenderSystem`。全窓・全ビューポートで 1 つ。フレーム末は `RenderSystem::EndRenderFrame`): 割り当ての無いフレームが `FramesUntilHeapRelease`(64)続いたヒープを破棄。空いた index は次の新規ヒープが再利用する。使われているヒープは縮めない(最小 128 MB)。大きさ・ピーク・論理サイズの内訳は `gpu.memdump`(`Docs/Design/GpuMemoryView.md`) |
| 大きい確保の警告 | 32 MB 以上の確保で予算を超えるなら `LogRhiMemory` Warning に名前とサイズを出す(溢れさせた犯人の特定用) |
| 内部解像度の自動制限 | `VideoMemoryRenderScaleLimit`(RenderSystem 所有・BeginRenderFrame で更新)。超過中は 120 フレームごとに上限を 0.85 倍(下限 `r.RenderScale.VramLimitMin` = 0.5)、空き 10% 以上で 1 段戻す。戻した直後の再超過で戻す待ちを倍にする。ViewportRenderer が `r.RenderScale` をこの上限でクランプ。`r.RenderScale.VramLimit 0` で無効。アップスケーラが自前の比を返す構成ではそちらが優先 |

下げる間隔(120)をヒープ回収(64)より長く取るのは、前の段で使われなくなったヒープが破棄されて使用量に
現れてから次を判断するため。

## 3. 採らないもの

- **Residency Manager**(コマンドリストごとの常駐セット): bindless では届きうるヒープを全部登録するしかなく、
  追い出しで CPU が止まる。Snowdrop もエディタ限定。Zen は bindless 一本なので導入しない。

## 4. 次(未着手)

- 進め方は §6(計測から)、Virtual Texture との共有は §7。
- テクスチャストリーミング。作るなら最初からタイルリソース(reserved resource)で:
  ヒープは同じ解像度の mip だけを入れる 64 MB 単位、回収は最高解像度のヒープから 1 mip ずつ、
  64 KB 未満の小 mip は通常テクスチャのまま、タイルのマップ更新はコピーキューでクリティカルパス外。
  予算の真実は OS 側(テクスチャ予算・品質設定を別に持たない)。受け手が増えたら `VideoMemoryStatus` を共通の入力にする。
  → **2026-11-28 に変更**: ストリーミングは固定のプール上限(`r.Streaming.PoolSizeMB` 既定 1000 MB)を既定で持つ(§8.2「予算は 2 段」)。
  OS の予算は 2 段目として残る。品質設定の項目はまだ無い。
- 診断手順: WPA の D3D Residency グラフで VidMmGlobalAlloc を拾い、GPUView の Object Viewer で
  AllocationFault / PagingOpVirtualTransfer を追う。

## 5. テクスチャストリーミングの注意点

§4 のストリーミングを作るときに踏みうる点。講演(Snowdrop)の経験と、Zen の現状(bindless 一本・caps 分岐なし・
cooked テクスチャは mip を一括ロード)から来るもの。

### 5.1 タイルの粒度と小さい mip

- 最小単位は 64 KB タイル。全テクスチャを reserved にすると、何も載せなくても 1 枚 64 KB かかる
  (5000 枚で約 300 MB。4 KB の低解像度 mip だけなら約 20 MB)。**mip チェーンが 1 タイルに満たないうちは通常の
  テクスチャのまま**にし、超えた時点で reserved に切り替える(Snowdrop と同じ 2 段構え)。
- 64 KB 未満の末尾 mip は D3D12 の packed mip(mip tail)にまとめられ、個別にはマップできない。
  **mip tail は 1 単位として常駐させる**(ストリームアウトの対象にしない)。
- タイルは形式によらず 64 KB 均一なので断片化しない。ヒープを「同じ解像度の mip」で分けるのは、
  断片化のためではなく**回収順(最高解像度から捨てる)を制御するため**。

### 5.2 マップされていない mip を読ませない

- マップされていないタイルの読み出しは、Tiled Resources Tier 2 以上なら 0、Tier 1 では未定義。
  Zen は caps で分岐しない方針なので、**機能フロア(`MeetsFeatureFloor`)に Tier 2 以上を加える**(現在のフロアは Tiled Resources Tier を見ていない)。
- 0 が返るだけでは黒く化けるので、**常駐している最も詳細な mip をシェーダでクランプする**
  (`Sample` の clamp 引数、または SRV の `ResourceMinLODClamp`)。bindless ではディスクリプタを作り直すと
  index が変わるので、テクスチャごとの「常駐下限 mip」をバッファに置き、シェーダがそれを読んでクランプする形が合う。
- 下限 mip の更新は、マップ更新とデータのコピーが GPU で完了した**後**に公開する(先に公開すると未マップ/未コピーを読む)。
- 新しくマップしたタイルの中身は未定義。コピーで埋めてから読む(Enhanced Barriers のレイアウト遷移も
  サブリソース単位で要る)。

### 5.3 マップ更新のコストと寿命

- `UpdateTileMappings` は CPU で重く、キューに積まれる。**専用のコピーキューで、クリティカルパスの外**で行う。
- ストリームアウト(アンマップ→ヒープのタイル解放)は、その mip を読んでいる GPU 作業が完了した後に行う。
  先に下限 mip を上げ → 使っているフレームが retire してから(`DeferUntilRetired`)アンマップする順序にする。
- 空になったヒープは破棄する(RenderGraph ヒープの回収と同じ考え方)。

### 5.4 予算への反応を 1 か所にまとめる

- 予算超過に反応する仕組みが複数あると互いに打ち消し合う(講演: Residency Manager がメニュー表示中に追い出した
  メモリをストリーマが使い、閉じたときに戻せず超過が続いた)。Zen には既に**内部解像度の自動制限**
  (`VideoMemoryRenderScaleLimit`)がある。ストリーミングを入れたら、**超過時はまず mip を落とし、それでも足りない
  ときだけ解像度を下げる**順序にし、判断する場所を 1 つにする(両方が同じフレームに縮めない)。
- 落とすときは必要量より少し多めに解放し、大きい確保が入った後に改めてストリームインする(Snowdrop の運用)。
  予算ぎりぎりまで使わず安全マージンを残す。
- 大きい新規確保(ヒープ・committed)が予算を超えそうなら、確保の前にストリーマへ空けさせる
  (`WarnIfAllocationExceedsBudget` の位置が差し込み口)。

### 5.5 cook とロード

- 今の cooked テクスチャは mip を一括ロードしている(`ResTexture`)。ストリーミングには、**mip ごとに読み出せる
  配置(mip 単位のオフセットとサイズ)**が cooked 形式に要る = 形式の版上げと全テクスチャの再 cook。
- どの mip が要るかの判断(画面上の大きさ・距離)を先に決める。GPU 側のフィードバック(sampler feedback)は後段。
  - compute(VisBuffer リゾルブ)で使えるのは `WriteSamplerFeedbackGrad` / `Level` だけ。暗黙微分の
    `WriteSamplerFeedback` / `Bias` は PS 専用で、SM 6.6 の compute 微分の対象にも入っていない
    (2026-09-29 に Zen-ShaderCompiler で確認: cs_6_6 で Grad/Level は bindless の DescriptorHandle 経由でも通り、
    暗黙版は DXIL 検証が「Opcode WriteSamplerFeedback not valid in shader model cs_6_6」で落とす)。
  - マテリアルのサンプルは `ZenMaterial.slang` の SampleGrad ヘルパーに集約されているので、同じ勾配で
    `WriteSamplerFeedbackGrad` を書くのが差し込み口になる。未確認: 実機での動作(フィードバックマップの生成・
    Sampler Feedback Tier の対応)。
- 資産の世代切り替え(`ResourceGenerationSwap.md`)と、ストリーミング中のテクスチャの差し替えがぶつからないこと
  (ストリーム中の要求は世代で無効化する)。

### 5.6 診断

- タイルのマップ漏れは GPU ページフォールト(DRED)として出る。ストリーマ自身の統計
  (常駐 mip 数・ヒープ数・マップ待ち)を `LogVideoMemoryStatistics` と同じ場所で出せるようにする。
- 予算の見える化を失わない(ストリーマが今どれだけ使っているか・プール上限・上限で諦めた量は常に出す。§8.2)。

## 6. 進め方(計測 → 推定表示 → 実験 → 形式変更)

ストリーミングは作る前に「要るか・どれだけ効くか」を測る。再 cook を伴う形式変更は効果を確かめてから。

| 段 | 中身 | 状態 |
|---|---|---|
| 1. 用途別の内訳 | `Device::CollectVideoMemoryBreakdown` / `LogVideoMemoryStatistics(N)` / コンソール `gpu.memory [N]` | 実装済(2026-09-29) |
| 2. 要求 mip の推定表示 | 画素ごとの「要る mip(三角形の UV 密度から)」と常駐 mip の差を色で出す | ビューモード 39 として実装(§8.4) |
| 3. 静的 mip 上限の実験 | 現行形式のまま全部読み、GPU には上位 mip を省いたテクスチャだけ作る(画質と GPU メモリの効果を見る) | ランタイムストリーマ(§8)が包含(`r.Streaming.ForceTopMip`) |
| 4. 形式変更とストリーマ | mip ごとの配置表(ディスク読み込み量・CPU メモリの削減)→ ランタイムのストリーマ(§4/§5) | ストリーマは実装(§8。GPU メモリのみ)・形式変更は未 |

### 6.1 内訳の定義(段 1)

- **割当量**(リソースごとの確保サイズ)と**ヒープ量**(作ったヒープ/ブロック)を分ける。差はブロック内の空き。
- 用途: 読み取り専用テクスチャ / RT・深度・UAV テクスチャ / バッファ / Upload・Readback / 加速構造(本体) / 加速構造(scratch)。
- RenderGraph のエイリアス用ヒープに置いた Placed テクスチャは同じメモリを時分割で共有するので、割当量に数えない
  (数えると二重計上)。ヒープ量(`aliasingHeapBytes`)と枚数だけ出す。
- どれも「確保した量」であり**物理 VRAM への常駐量ではない**(OS が退避していればシステムメモリにある)。OS の値は別に出す。
- 上位 N 件: 名前(読み取り専用テクスチャは `Texture <Guid>`)・寸法・形式・mip 数・割当量・
  **最も細かい mip を 1〜2 段省いた場合の理論削減量**(D3D12 の配置要件で測った差。読み取り専用テクスチャのみ)。

### 6.1.1 初回の実測(2026-09-29・Debug・Sponza・1278x684・frame 300/900 で同値)

| 項目 | 値 |
|---|---|
| OS の使用量 / 予算 | 約 550〜570 MB / 7250 MB |
| 読み取り専用テクスチャ | 35.8 MB(38 枚。最大でも 2048² BC1 = 2.7 MB) |
| RT/深度/UAV テクスチャ | 125.4 MB(58 枚。1278x684 RGBA16F の履歴が 7.5 MB × 8 枚など) |
| バッファ | 117.9 MB(1497 個) |
| Upload/Readback | 割当 43.8 MB / ブロック 131.6 MB(トランジェントリング 48 MB を含む) |
| 加速構造 | 本体 35.4 MB + scratch 33.7 MB(378 BLAS。scratch は再ビルド用に保持) |
| エイリアス用ヒープ | 128 MB × 1(Placed 46 枚) |
| 最も細かい mip を省いた場合の理論削減量 | 1 段 25.7 MB / 2 段 32.1 MB |

- この規模では**テクスチャは OS 使用量の 1 割未満**で、ストリーミングの効果は小さい。大きいのは解像度に比例する
  RT/履歴、バッファ、加速構造(scratch を含む)、Upload/Readback のブロック。
- Bistro は cook が失敗(メッシュの ImportedMeshGeometry が旧形式 = FBX の再 import が必要)で未計測。
  テクスチャの多いシーンでの計測が段 2 に進む前提。

### 6.2 推定表示の位置づけ(段 2)

- 表示するのは**要求 mip の推定**(SampleGrad の勾配から計算したもの)。実際の読み取り履歴ではない。
- **画素の色で「捨てられる量」は決まらない。** 同じテクスチャを遠景と近景で共有していれば、遠景が全面「余剰」でも
  近景のために細かい mip が要る。削減量を判断する段では、**テクスチャごとに最も細かい要求 mip を集約**し、
  複数の視点とカメラ移動で確かめる。
- 最初は対象テクスチャを選んで表示できれば十分(全テクスチャの集約は次の段)。

### 6.3 静的上限の実験は形式変更の前にできる(段 3)

- 現行の cooked 形式で全 mip を CPU に読んだまま、GPU には上位 mip を省いたテクスチャだけ作れば、
  **画質と GPU メモリの効果は再 cook なしで試せる**。ディスク読み込み量と CPU メモリの削減は形式変更(段 4)で得る。
- BC 形式は最上位寸法をブロックの倍数へ切り上げる(内訳の理論削減量も同じ丸めで計算している)。

## 7. 将来の Virtual Texture を見据えて

いずれ Virtual Texture(巨大テクスチャのページ単位の常駐。地形の表面合成や大きなデカール/ペイント層の
Runtime Virtual Texture を含む)にも対応する。テクスチャ単位のストリーミングを作るときに、次を VT と共有できる形にしておく。

- **要求の表し方**: 「どのリソースの・どの mip を・どの範囲(領域)」で表す。テクスチャ単位のストリーミングは
  範囲 = 全体の特殊な場合として扱い、VT のページ要求(mip + ページ座標)と同じ入口に載せる。
- **物理メモリ**: タイルリソースの 64 KB タイル用ヒープと、VT の物理ページキャッシュは同じ予算で管理する
  (予算判断は §5.4 のとおり 1 か所。VT のページキャッシュも「捨てる候補」に入る)。
- **要求の出どころ**: テクスチャ単位は CPU の見積もり(UV 密度 × 距離)で足りるが、VT は画面のフィードバック
  (どのページを読んだか)が基本になる。VisBuffer リゾルブの compute では `WriteSamplerFeedbackGrad` か
  自前のフィードバックバッファ(ページ ID を低解像度で書く)を使う(§5.5)。どちらも同じ要求の入口へ流す。
- **シェーダ側**: テクスチャ単位は「常駐下限 mip でクランプ」、VT は「ページテーブルで間接参照」。マテリアルの
  サンプルは `ZenMaterial.slang` のヘルパーに集約されているので、ここを差し替え点にする(材質ごとに書かない)。
- **ページの境界**: VT はフィルタのためにページへ境界(border)を持たせる。タイルリソースの 64 KB タイルとは
  粒度・配置が違うので、物理メモリの管理は共有しても、ページの形式は別に持つ。
- **cook**: テクスチャ単位の mip 配置表(§5.5)と、VT のページ分割(タイル化・境界付き)は別の cook 出力。
  どちらも「閉じたデータとして cook で確定」する。
- 地形は既にノード層(ノードごとの Texture2DArray)で距離に応じて持っている。地形の表面合成を RVT に寄せるかは
  VT 着手時に判断する。

### 6.1.2 内訳から見つけた無駄の解消(2026-09-29)

- **BLAS の scratch**: 静的メッシュの BLAS は一度ビルドしたら作り直さないのに、scratch(本体と同程度)を持ち続けていた。
  ビルドしたフレームが終わったら `Device::ReleaseAccelStructScratch` で返す(RenderMeshSystem::BeginBlasUpdate)。
  Sponza で 33.7 MB → 0.1 MB(残りは毎フレーム作り直す TLAS の分)。以後その BLAS の再ビルドは不可(BuildBlas が assert)。
- **Upload ページ**: GpuUploadManager のページはロード時に増えたまま縮まなかった。Free のまま 120 回続いたページを
  2 枚まで破棄する。Sponza で Upload/Readback の割当 47.8 MB → 11.8 MB。ただし D3D12MA の Upload ブロック(131.6 MB)は
  残りの割当(トランジェントリング 16 MB × 3 等)が複数ブロックに散っているので返らない。リングはフレーム使用量の最大が
  0.2 MB なので、チャンクを小さくする余地がある(未)。

## 8. テクスチャストリーミングの実装(2026-09-29)

### 8.1 形

| 部品 | 場所 | 中身 |
|---|---|---|
| 予約テクスチャ | RHI `CreateReservedTexture` / `GetReservedTextureTiling` / `CreateTileHeap` / `UpdateReservedTextureMappings` | 仮想アドレスだけ確保し、mip 単位(と mip tail 全体)で 64 KB タイルをマップ。SRV の bindless index は生存中不変 |
| 既知の固定番号 | RHI `WellKnownSrv` / `BindWellKnownBufferSrv` | bindless の先頭 4 個を予約。0 = 常駐下限 mip 表。結ぶ前は null SRV(読み出し 0) |
| ストリーマ | Renderer `TextureStreamer`(RenderTextureSystem 所有) | 登録・要求の集約・読み込み/追い出し・タイルヒープ(4 MB 単位・mip を複数範囲へ分割配置・OffsetAllocator)・常駐下限 mip 表 |
| 見積もり | `TextureStreamer::AccumulateView`(ViewportRenderer がビューごとに呼ぶ) | インスタンスの距離 × 画面解像度 × **サブメッシュの UV 密度(cook 時)** → そのスロットのマテリアルのテクスチャへ要求(`MeshMaterialBinding::streamingTextureSrvs`)。既定は密な番号の表 + チャンク並列(§8.7) |
| mip の取り出し | `ITextureMipSource`(Renderer)/ `CookedTextureMipSource` + `TextureMipReader`(RenderIntegration) | cooked テクスチャの mip ごとの bulk チャンクを専用スレッドで読む |
| シェーダ | `ZnShaders/Scene/TextureStreaming.slang` + `ZenMaterial.slang` のサンプルヘルパー | 常駐下限 mip でクランプ(SampleGrad/Sample の clamp、SampleLevel は max)。マテリアルのサンプルは全てここを通る |

### 8.2 契約

- **対象**: 予約テクスチャで作れるもの全て(mip が揃い、mip 0 が 1 タイルより大きく、mip tail を持つ。形式・寸法で
  ストリーマが断ったものは通常テクスチャ)。`r.Streaming.Enabled 0` は対象から外すのではなく、同じ経路で全 mip を求めるポリシー(下の段階 5)。使われ方はテクスチャではなく**常駐要求**が持つ(下の「常駐要求」)。
- **常駐下限 mip 表**: bindless SRV index ごとに 1 バイト。bit 0..6 = 常駐している最も細かい mip、bit 7 = ストリーミング中の印。
  対象外は 0(クランプなし)。
- **キュー**: 予約テクスチャは**同時アクセス(`ALLOW_SIMULTANEOUS_ACCESS`)= レイアウトは COMMON 固定**。レイアウト遷移をしないので
  コピーキューが mip を書き、描画キューが別の mip を読める(同時アクセスが要る = Enhanced Barriers 仕様)。マップ更新とコピーは
  **コピーキュー**(描画キューのクリティカルパスの外)。
- **読み込み**: ピクセルを取り出す(mip の取り出し口があればディスクから非同期。まだなら次のフレーム)→ マップ + コピーを
  コピーキューへ提出 → **後のフレームでその SyncPoint の完了を見てから**常駐に数え、表を下げる(描画キューは完了済みの待ちを入れる
  だけ = 止まらない)。1 テクスチャ転送中 1 枚・粗い側から 1 段ずつ。1 フレームの合計は `r.Streaming.MaxUploadMBPerFrame`。
  転送中に常駐側が落とされたら、その mip は使わずマップごと返す。
- **作成時の mip tail**: ピクセル列が mip tail を含む(手続き生成・旧形式)ならコピーキューで書き、この時だけ描画キューを
  コピー完了に待たせる。含まない(CAS の資産 = メタデータだけ)なら取り出し口から**非同期に**読み、コピー完了を見たフレームで
  表示できる(下の「メタデータとピクセルの分離」)。
- **追い出し**: 要求が常駐より粗い状態が `r.Streaming.DropDelayFrames` 続いたら、表を上げてから、そのフレームが GPU で終わった後
  (+MaxFramesInFlight+1。非同期コンピュートの読み出しも含めて)にアンマップ・タイル解放。
- **追い出し待ちの再要求**: その mip は**追い出し待ちのタイルのまま常駐へ戻す**(マップも中身も生きている = 再マップしない)。
  新しいタイルへ再マップすると、古い表で読みうる実行中の描画とマップの差し替えが別キューで競合する(同時アクセス指定は
  この同期を肩代わりしない)。新しいタイルへのマップは、読みうる描画が終わって追い出しが済んだ後だけ(レビュー 2026-09-29 の P1)。
- **予算は 2 段**(2026-11-28。それまでは既定で上限なし = OS の予算にだけ従っていた。固定のプール上限を既定にするのはユーザーの決定)。
  - **プール上限**(`r.Streaming.PoolSizeMB`。**既定 1000 MB**。常駐タイルの合計 = mip tail を含む): ストリーミングが使ってよい量を
    先に決める固定の予算。VRAM の量では変えない(機種で使用量が変わらない = 予算を立てられる・他の機能と分けられる)。
    - 既定値の出どころ: 比較対象のエンジンが同じ場面(Venice)で使っていた設定(ストリーミングのプール 1000 MB・VRAM の量で絞らない)に
      合わせた。Zen 側で値を詰めた結果ではない。機種ごとに値を変える仕組み(品質設定の項目)は未実装で、変えるなら CVar で指定する。
    - **収め方**: 毎フレーム、全テクスチャの目標(見積もり + 常駐要求 + ポリシー)を決めた後、合計が上限を超えるなら目標を粗くする
      (`TextureStreamer::FitTargetsToPool`。デバイスに依らない静的関数)。結果は**今の要求・今の常駐・上限だけで決まる**
      (`_entries` の走査順や入力の並びに依らない)。
    - **粗くする順**: 「1 段粗くして空く量 ÷ 失う細かさ」の大きいものから。空く量 = 今の目標の mip のタイル(大きいテクスチャの細かい mip
      ほど大きい = 4096² は 2048² の 4 倍)。失う細かさ = 粗くした後の mip − 見積もりの端数つきの mip(端数のぶん余裕があるテクスチャは
      小さい。同じテクスチャの 2 段目は 1 大きくなる = 1 枚を続けて粗くしない)。端数つきの mip が無い / 非有限なら 1 段 = 1。
      同点は資産の id(無ければ SRV の番号。SRV の番号は読み込みの到着順で変わるので、資産由来のテクスチャ同士では使わない)。
      - 画面で占める面積は見積もりが持っていないので使っていない。この式は実質「大きいテクスチャから」になる(空く量の差 4〜16 倍に対し、
        失う細かさの幅は 20 倍まで)。全体に一律の補正を掛ける方式との比較は下の実測の 1 視点だけ。
    - **揺れ止め**: 今常駐している mip を落とす段は、失う細かさを 1.25 倍に数える(`kPoolResidentStickiness`)。要求が境で揺れても、
      差がこの倍率を超えるまでは今あるものを残す(落として読み直す往復をしない)。差が大きくなれば入れ替える(先に読んだものが居座らない)。
    - **粗くしないもの**: 受け入れ済みの常駐要求が守る mip と mip tail。それだけで上限を超えるなら超えたままにする(上限を後から下げたとき、
      受け入れた後にテクスチャが増えて mip tail が増えたとき)。`r.Streaming.Enabled 0`(全 mip を求める)と `r.Streaming.ForceTopMip`(診断)は
      上限より優先する(目標を粗くせず、読み込みも上限で止めない)。
    - **上限が詰まっているとき**: 読み込みは上限に空きがある分だけ。空きが無くて読めないものがあれば、収めた後の目標より細かく常駐して
      いるものを、通常の追い出しの遅延(90 フレーム)より早く落とす(8 フレーム以上そうなっているものだけ・大きいものから・
      量は「上限を超えている分 + 読めなかった分(1 フレームに読める量まで)」・1 フレーム 64 枚まで。2026-11-29 に 4 枚から増やした = 下の
      「動き続けたときの追従」)。常駐が上限を超えているとき(上限を下げた直後)は待たない。落とすのは目標より細かい分だけで、目標どおりの mip には
      触らない。追い出し待ちの mip を戻すとき(`TryRestorePending`)は上限を見ない(タイルは解放前でヒープに残っている)ので、常駐は一時的に
      上限を超えうる(次のフレームで戻す)。タイルヒープは 4 MB 単位で解放待ちもあるので、確保量は上限より大きい。
    - **常駐要求の受け入れ予算**(`ResidencyBudgetBytes`)は「上限 − mip tail」と OS の予算の小さい方。1 件ずつの要求は従来どおり、入らなければ
      即座に `OverBudget` で失敗する(全 mip が要る宣言 = 植生の密度マップ・地形の層・動的マテリアルも同じ。上限 1000 MB に対して
      これらの合計が大きい場面では失敗しうる = 上限を上げるか、宣言を減らす)。
    - **先読み(カメラカット)は収めてから出す**: `PrefetchView` は見えている全テクスチャの要求を `RequestFittedResidency` にまとめて渡す。
      合計が受け入れ予算を超えるなら、上と同じ順で求める mip を粗くしてから要求する(先着順に失敗させない・1 枚ごとの警告を出さない)。
      先読みが要求を持っている間(最長 60 フレーム)は、その分が受け入れ予算を使う = その間の別の全 mip 要求は入らないことがある。
    - **見え方**: `gpu.memdump` の `streaming.budgetLimitedTextures` / `budgetShortfallBytes`(目標を粗くした数と、それで諦めた量。0 = 要求が
      上限に収まっている)。テクスチャごとには `targetMip` が `wantedMip` より粗い。撮影の「落ち着いた」判定は目標 = 常駐で通るので、
      上限で粗くなっていても撮影は止まらない(ログには出ない。ダンプで見る)。
    - **実測**(2026-11-28・Debug・Venice c01・1920x1080・AA なし・静止 1 視点。基準 = 全 mip 常駐の画との差が 8/255 を超える画素):
      上限なし 1,068 MB / 0.065%(= 基準との差の下限)、512 → 498 MB / 0.065%、256 → 256 MB / 0.071%。
      全テクスチャを一律に 2 段粗くして 256 MB にした場合は 0.158%。
    - **確かめていないこと**: 動くカメラでの出し入れの量(`stats.TextureStreaming` の flips)・他の視点での画・要求が上限を大きく超える
      場面(この計測の時点では見積もりは視錐台と遮蔽を見ていなかった。今は見えていない物を 1 段粗く要求する = §8.5)。
    - `r.Streaming.PoolSizeMB 512` を指定した過去の計測(MeshletBench など)とは挙動が違うので、数字を直接比べられない
      (以前: 超過で読み込みを止め、大きい順に落とす)。
  - **OS の予算超過**: 読み込みを止め(常駐要求の分は除く)、目標に関係なく常駐の大きいものから 1 フレーム 4 枚まで 1 段ずつ落とす。
    内部解像度の自動制限(§2)は 120 フレーム待つので、先にこちらが効く。プール上限とは別の段で、上限内でも OS の予算を超えれば働く
    (VRAM の少ない機種)。`r.Streaming.PoolSizeMB 0` はこの段だけにする(上限なし)。
- **ピクセル**: cooked テクスチャは **mip ごとの bulk チャンク**(`TextureProduct::pixelChunk + i = mip i`、`mipChunkCount`)。
  取り出し口がある資産はストリーマが CPU にピクセルを持たず、要る mip を `TextureMipReader`(専用スレッド)で該当チャンクだけ読み、
  コピーを積んだら捨てる。手続き生成(FromPixels)等の読み直せないテクスチャは従来どおり CPU に全 mip を持つ。
- **メタデータとピクセルの分離(再設計 段階 3・2026-09-29)**: CAS の mip を持つ `ResTexture` は**ピクセルを読まない**
  (メタデータ + 取り出し口だけ。`FirstLoadedMip = MipCount`)。初期常駐は **GPU のタイリング**が決める mip tail で、描画側が
  予約テクスチャを作ってから取り出し口で非同期に読む(旧: 64 KB の目安でロード時に読む → 廃止)。ストリーマが引き受けない資産
  (1 タイルに収まる小ささ・対象外の形式)は `RenderTextureSystem` が全 mip を非同期に読んでから通常テクスチャで作る
  (`PendingCreation`)。**同期の読み込みはどこにも無い**(`ITextureMipSource::ReadMipBlocking` は削除)。
  - **表示できるまでは代替**: `Resolve` は表示できる(mip tail / 全 mip を GPU で書き終えた)まで Invalid を返す。マテリアルは既定値で描き
    (`MaterialBindingCache` が「表示待ちのテクスチャ → 材質」を記録)、表示できたら `CollectResidencyChangesSince` の変化で
    `RenderSceneBinder` が材質の結線を捨てて引き直す(Reloaded と同じ)。他の結線は Ready と同じ扱いで引き直す。ロード画面・暗転は要らない。
  - **失敗**: mip tail が読めなければ表示できないことが確定する(`HasFailed`・変化も届く・要求は ReadFailed)。通常テクスチャの
    読み込み失敗も同様(再ロードまで作らない)。
  - 撮影の待ち合わせ: `PendingTextureCount`(サムネイルはこれが 0 になるまで待つ。上限あり)。ゲート一般は段階 5。
  - 検証: RendererTests `TailIsLoadedAsyncBeforeDisplay` / `TailReadFailureIsExplicit` / `ResolveReturnsInvalidUntilDisplayableForBothPaths`、
    EngineTests `TextureProductMipChunk.LargeTextureLoadsMetadataOnly`。
- **常駐要求(再設計 段階 2・2026-09-29)**: `TextureStreamer::RequestResidency(srv, finestMip)` → 識別子
  (`TextureResidencyRequest`)。状態 = Pending / Ready / Failed(理由 `TextureResidencyFailure`)。旧 `Pin`(同期)・
  `RequestFullResidency`・`RenderTextureSystem::TextureAccess`・`r.Streaming.BlockingFullResidency` は廃止。
  - **受け入れ判定**: 要求が守る範囲(finestMip から mip tail の手前までのタイル)が広がる分を、受け入れ済みの合計
    (`committedBytes`)に足して予算(`ResidencyBudgetBytes` = OS 予算 − ストリーミング以外の使用量と、プール上限(`r.Streaming.PoolSizeMB`。既定 1000 MB)の小さい方。
    どちらも mip tail を引く)を超えるなら**即座に Failed(OverBudget)**(ログも出す)。自動の再試行はしない。
  - **守る**: 受け入れた要求の mip は返すまで落とさない(見積もりの要求が途絶えても、予算超過の追い出しでも)。後から来た要求が
    優先度で押しのけることもない(入らなければ後から来た方が失敗する)。予算超過で落とすのは要求が守る範囲より細かい mip だけ。
    読み込みは要求の分を先に・プール上限を見ずに行う(受け入れ時に数えてある)。
  - **明示的な失敗**: 読み出し失敗(`MipAcquireResult::Failed` / 大きさ違い → 以後その mip より細かくは読まない)= ReadFailed、
    タイル確保失敗 = OutOfTileMemory、揃う前の破棄 = TextureReleased、無効 SRV = InvalidTexture。変化(Pending → Ready / Failed)は
    `TakeResidencyChanges` で 1 回だけ届く。ストリーミング対象外(通常テクスチャ)は即座に Ready。
  - **同期 I/O なし**: 要求は状態を見るだけ。揃うのはフレームの先頭(転送完了を見てから常駐に数える = 描画キューはその後)。
  - **結線層**: `RenderTextureSystem::AttachResidency(srv, finestMip)` = 要求をテクスチャの寿命(Invalidate / 破棄で返す)に結び付ける
    (同じか細かい要求があれば再利用。失敗済みなら取り直す。より細かい要求が入らなければ既存を残す)。状態変化は
    `CollectResidencyChangesSince` → `RenderSceneBinder::ApplyPendingAssetEvents` が Ready 扱いで引き直す。
    `TextureResidency::MipUse`: OnDemand(マテリアル。要求なし)/ AllMipsClamped(動的インスタンスの上書き・9 枚目以降。要求を結び付けて
    SRV はすぐ渡す。入らなければ粗いまま)/ AllMipsRequired(クランプなし。Ready まで SRV を渡さない。Failed なら未解決のまま)。
  - 検証: RendererTests `TextureStreamerTest.ResidencyRequest*` / `AttachedResidency*`。
- **使われ方は依存解決時に宣言する(再設計 段階 4・2026-09-29)**: 参照フィールドに `ZNPROPERTY(FullMipResidency)`
  (リソース参照のみ。ZenHeaderTool が検査)→ `ReflectedFieldFlags::FullMipResidency` → schema.json の flags → C# `PropertyFlags`
  → cook(`PrefabJsonWriter.CollectAssetReferenceUsages`)が ImportMap 行の **byte 21 = `AssetRefUsage`** に書く(従来の行は 0 =
  宣言なし。golden 不変)。ランタイムは参照元をデコードした時点(fan-out = 参照先のロードより前)で `ResourceManager::DeclareUsage` し、
  ライブ World の参照代入(`ReadComponentValues`)もフィールドの宣言から同じく宣言する。`RenderSceneBinder` はテクスチャの Ready 時
  (ロード済みへ後から宣言が来たら `CollectUsageDeclarationsSince`)に `RenderResourceBridge::PrepareDeclaredTexture` で
  **バインドを待たずに** GPU 実体の作成と全 mip の常駐要求(表示前でも `FindRegisteredSrv` で結び付ける)を出す。
  付いているのは植生の密度マップ(`FoliageScatterComponent::_densityMap`)。地形レイヤーのテクスチャは ImportMap に無い
  (地形資産のレコードから引く)ので従来どおりバインド時に要求する。
  検証: EngineTests `ResourceDependencyTest.ImportUsageIsDeclaredBeforeDependencyIsReady` / `FullMipResidencyFlag.*`、
  C# `PrefabJsonWriterTests.ReferenceUsage_FollowsFieldFlagAndRoundTripsThroughImportMap`(ZenEditor.Tests は別作業の
  App ビルド不良で一括実行できず、該当ファイルだけ切り出して実行)。
- **無効化はポリシー・ゲートと先読み・再ロード(再設計 段階 5・2026-09-29)**:
  - **`r.Streaming.Enabled 0` = 全 mip を求めるポリシー**: 別の経路(旧: 通常テクスチャ + 同期組み立て)ではなく、同じ予約テクスチャ・
    非同期の読み込みで全テクスチャの目標を mip 0 にし、予算超過でも落とさない。既存のテクスチャへ即座に効き、戻せば通常の管理。
    Sponza 実測: 34 枚・常駐 35.1 MB(有効時 26.3 MB)。
  - **ゲート(`TextureResidencyGate`)**: 要求の束を `Poll` して Waiting / Ready / Degraded(失敗あり)/ TimedOut(上限フレーム)。
    描画は止めない = フェードを保つ・カットを遅らせる・待たずに進むは呼び出し側が決める(ロード画面・暗転を必須にしない)。
    `SummarizeResidency` で束を集計。`Release` で束の要求を返す。
  - **先読み(`TextureStreamer::PrefetchView`)**: 任意の view について AccumulateView と同じ見積もりで要る mip までの常駐要求を出す
    (次のショット・カメラカットの前に揃える)。受け入れ判定は通常どおり。
  - **再ロードは旧世代で描く**: `RenderResourceBridge::InvalidateTexture` は `RenderTextureSystem::Supersede`(即時退役をやめた)。
    新しい世代が表示できるまで `ResolveWithFallback` / `TextureResidency::EnsureWithFallback` が旧世代の SRV を返し(provisional)、
    材質は表示待ちとして記録 → 表示できた通知で引き直す。旧世代は新しい世代が表示できてから 3 フレームの猶予の後に退役。
    新しい世代が読めなければ旧世代を使い続ける。全 mip が要る利用(クランプなし)は旧世代の常駐を確かめられないので待つ。
  - 検証: RendererTests `StreamingDisabledIsAllMipsPolicyOnTheSamePath` / `ResidencyGateWaitsForBundleWithoutBlocking` /
    `ReloadKeepsOldGenerationUntilNewIsDisplayable`。
- **再ロードは旧世代の組を保持する(残件 1・2026-09-29)**:
  - `ResourceManager::Reload` は Ready だった正本を**前世代**として保持し(`KeepPreviousGeneration`)、新しい世代が Hard 閉包ごと
    Ready になるまで `TryGet` が前世代を返す(`IsServingPreviousGeneration`)。新しい世代の読み込みが失敗したら前世代を返し続ける。
    再ロードでは材質の結線を捨てない(`RenderSceneBinder::ApplyAssetPathRegistered`)。
  - `MaterialBindingCache`: 結線ごとに「材質の世代・完全か・焼き込んだテクスチャの世代」を持つ。完全 = 焼き込んだテクスチャが全て
    新しい世代で表示できる(表示待ち・旧世代の代用・読み込み失敗が無い)。`Invalidate` は完全な結線を**旧い組**として残し、
    次の結線が完全になるまで `Resolve` は旧い組を返す(新しいテクスチャが失敗したら旧い組のまま)。
  - 旧い組が焼き込んだテクスチャの世代は `RenderTextureSystem::AddGenerationHold` で保持し、保持が外れるまで退役させない。
    置き換え予定の世代は「後継が表示できる + 旧世代に全 mip の常駐要求があれば後継の同じ要求も Ready + 保持 0 + 3 フレームの猶予」で退役。
    `RenderResourceBridge::ResolveTexture`(植生の密度マップ・地形レイヤー)も後継が使えるまで旧世代を代わりに返す。
  - 検証: EngineTests `ReloadServesPreviousGenerationUntilNewIsReadyAndOnFailure`、RendererTests
    `SupersededGenerationWaitsForHoldsAndSuccessorResidency`、実機 Sponza(`asset.reload <guid> [新パス]` 開発コマンドでカーテンの
    テクスチャを再ロード: 直後は「旧い組で描きます」→ 約 0.3 秒で「新しい結線を採用」。存在しないパスで失敗させても既定の材質へ落ちない)。
  - 静的メッシュ自身の再ロードも、新しい世代が使えるまで旧世代で描く(2026-11-16。GPU 実体は世代ごとで、その世代の資産が
    消えた時に退役する。`RenderThread_WorldPartition_FastGeo_Review.md` §7-6)。スキンメッシュは従来どおり即時に退役。
- **ゲート・先読みの接続(残件 2・2026-09-29)**:
  - **ショット切り替え**: 実行時のショット切り替え = CameraDirector のカット(`Cut` / C# `Camera.Cut` / `camera.cut`)。ランタイムの
    シーケンス再生器はまだ無い(`SequenceEvaluation` は純関数のみ)ので、シーケンスのショット表からの先読みは**未接続**。
    `ViewportRenderer` がテンポラル履歴の無効化(カット・リサイズ・シーン差し替え)を見たら `RenderSystem::PrefetchAfterCut` で
    新しい見え方の常駐要求を出す(60 フレームで必ず終端。同じ viewport の次のカットは前の先読みを打ち切る)。
    切り替える前の先読み: C# `Camera.PrefetchTarget(entity, maxWaitSeconds)` → チケット → `GetPrefetchState` / `CancelPrefetch`
    (`CameraDirector::SampleSource` で次のカメラの今の姿勢を作り `RenderSystem::PrefetchView`)。
  - **暗転明け**: 画面フェードは無かったので最小の `ScreenFade`(Engine。`RenderViewSettings::screenFade` → トーンマップの出力に掛ける。
    UI・デバッグ表示はトーンマップの後に描くので暗転しない)を足した。`FadeIn(seconds, waitForTextures, maxWaitSeconds)` は
    今のカメラの見え方を先読みし、ゲートの終端(揃った / 失敗混在 / 時間切れ / 打ち切り)か上限秒で戻し始める = 待ち続けない。
    C# `Screen.FadeOut / FadeIn / TryGetFade`、コンソール `screen.fadeout` / `screen.fadein [秒] [待つ] [上限秒]`。interop v37。
  - 検証: EngineTests `ScreenFade.*`(揃う・待ち続けない・打ち切り)、ScriptingTests `ScriptPresentationTest`(C# → native)、
    実機(Sponza / PL_SponzaPlay --play): 暗転明け = 34 件揃って戻る / 予算を絞って 31 件失敗 → Degraded で戻る / 上限 0.03 秒 →
    待たずに戻り、ゲートは TimedOut / 起動直後の連続カット = 前の先読みを打ち切り、次が揃う。
  - 未接続: シーケンス再生器(存在しない)、サムネイルの view 単位のゲート(`PendingTextureCount` で mip tail までを待つまま)。
    C# の `Camera.PrefetchTarget` が実際のカメラで要求を出す経路は実機未確認(テストはカメラ添付の無い World で 0 を返すまで)。
- **地形レイヤーの依存テクスチャ(残件 3・2026-09-29)**: 地形 cook(`WriteTerrainProduct`)がレイヤーの albedo / normal / arm を
  ImportMap へ **Soft + FullMipResidency** で列挙する(Hard だと欠けたテクスチャで地形ごと依存失敗になる)。ResourceManager は
  使われ方が宣言された Soft 参照を fan-out 時に先読みし(親の Ready は待たせない)、cook の閉包も辿る。GPU 実体の作成
  (`CreateTerrainFromJob`)は準備状態を見るだけで、使えない層は無効で作り、テクスチャの状態変化(`CollectResidencyChangesSince`)で
  `RenderResourceBridge::RefreshTerrainLayerTextures` → `RenderTerrainSystem::SetLayerTextures` が層テーブルの 1 行だけ書き換える。
  検証: EngineTests `LayerTexturesAreListedAsSoftImportsWithFullMipUsage` / `SoftImportWithUsageIsPrefetchedWithoutBlockingParent`、
  RendererTests `TerrainEditGpuTest.LayerTexturesCanBeRewrittenAfterCreation`。層を書き換えたら `TerrainFeature::MarkSurfacesDirty` で
  そのシーンのインスタンスの地表合成(ノードごとの合成 Albedo = 層テーブルを合成時に読む)を作り直す(これが無いと層テーブルは
  変わっても絵が変わらない = 実機で見つけた漏れ)。
  **実機確認済(2026-09-29)**: 検証用コピー `River/T_RiverValley_LayerTest`(Sponza の床 = ベース・レンガ = 15〜30° の斜面)+
  `River/PL_River_LayerTest`(PL_River の地形参照だけ差し替え)。cook の閉包が 3 枚の層テクスチャを辿り、実行時は地形 GPU 実体を
  層無効のまま作って、テクスチャが使えた時点で層 0 / 1 を引き直し、近景で床のテクスチャが出る(元の PL_River = 0 層は単色)。
  旧形式の cooked 地形は再 cook まで ImportMap に載らない。地表合成の作り直しは引き直したブリッジのシーンだけ(同じ地形を
  別シーンでも描く場合、そちらは次の再合成のきっかけまで古い合成のまま)。
- **世代(再 cook と読み込みの競合。2026-09-29)**: cooked テクスチャの mip は **CAS**(product と同じディレクトリの
  `cas/<xxHash128>.bin`。C# `AssetCas` と同一規約)に置き、product はその内容ハッシュを参照するだけ(`WriteTextureProduct` →
  `StoreAssetCasChunk` + `SaveAssetFileWithChunkRefs`)。再 cook は新しい内容を新しい名前へ書く = **一度公開した blob の中身は変わらない**。
  `ResTexture` はロード時に自分の mip の blob を**ピン**する(`AssetChunkSource` → `CasPins`。下の「CAS の寿命と GC」)。
  後から読む mip(`ReadMip` / `CookedTextureMipSource` / 読み込みスレッドの要求)は内容アドレスの blob を読むので、
  同じパス・同じ形式・同じ大きさで内容だけ変えて再 cook しても、**旧世代は旧 mip、新世代は新 mip** を読む。読み込み要求は取り出し口を
  共有で持つ = 世代や GPU テクスチャが先に破棄されても、要求が残る間はピンが残る(GC が回収しない)。CPU ピクセルの読み直し
  (`EnsureCpuBulk` → `AdoptBulk`)は mip の CAS 参照が一致しない世代からは引き取らない。ファイル内(旧形式 InlineOffset)のチャンクは
  パスの書き換えで別世代を読みうるので、後から読まない(ロード時に全 mip を読む = 再 cook で CAS へ移る)。
  検証: `EngineTests` の `TextureMipGeneration.*`(同形状・内容違いの再 cook / 使用中・読み込み要求中のピン / 手放した後の記録)。
- **CAS の寿命と GC(残件 4・2026-09-29)**: blob ごとにファイルハンドルを持ち続ける方式(旧)をやめ、**寿命を明示**する。
  - ピン: `CasPins::Pin / Unpin`(C++ Asset)。CAS ディレクトリごと・プロセスごとに 1 本の記録 `cas/.pins/<pid>-<id>.pin` へ
    `+<HEX32>` / `-<HEX32>` を追記する(0↔1 の変化だけ)。記録はそのディレクトリのピンがある間ずっと開いたまま(読み書き共有・**削除は拒む**)。
    ディレクトリのピンが 0 になったら閉じて消す(次のピンで新しい記録を開く。一時的な CAS ディレクトリごとにハンドルを溜めない)。
    `AssetChunkSource` は生存中その blob をピンし、読むたびに開いて閉じる(持つハンドルは記録 1 本だけ)。
  - GC: `AssetCasGarbageCollector.Collect`(C# ZenEditor.Core)/ CLI `zen cas gc [--dir] [--grace-minutes 10] [--dry-run]`。
    参照 = 同じディレクトリのアセットの ContentHash チャンク + 記録(同じディレクトリと派生キャッシュの `.cookmanifest`)が指す product 実体と
    そのチャンク + 生きているプロセスのピン(排他で開けない記録 = 生存。開ける記録 = 終了したプロセスの残骸 → 消す)+ 猶予より新しい blob
    (書き手は既存 blob を再利用したとき更新時刻を進める = 公開前の cook を守る)。これ以外の `*.bin` と古い `*.tmp` を消す。
  - 検証: C# `AssetCasGarbageCollectorTests`(参照・記録の実体とチャンク・生存/残骸のピン・外したピン・猶予・再利用の更新時刻)、
    実機: Sponza 実行中に `zen cas gc --dry-run` = 生きている記録 1・読んだピン 379、終了後 = 0(残骸として数える)。
    Sandbox の実データで実行(2026-09-29): 1904 個中 94 個(0.9 MB)と終了済みプロセスのピン記録 17 本を削除 → 再実行は 0 個。
    削除後の再 cook(ツールの指紋変化で 427 個)でも消した 94 個は 1 個も作り直されず(= 必要な blob は消していない)、
    3 回目の cook は全て最新・Sponza はロード失敗なしで描画(既存の欠け 2 件は無関係)。削除前の cas はバックアップ済み(作業用)。
  - 注意: GC 以外で blob を消されると守れない(読み出しが失敗 = 明示的な読み込み失敗)。Windows 以外は記録の削除拒否が効かない
    (GC の生存判定ができない = GC は Windows で回す)。派生キャッシュの記録そのものの期限切れは扱わない(記録が残る限り実体も残る)。
- **生成マテリアル**: クランプはシェーダに入るので、`ZenMaterial.slang` の変更は再 cook が要る(マテリアル cook のキーに ZnShaders の
  内容が入っているので自動で古い扱いになる)。**古い cooked マテリアルがストリーミング中のテクスチャを読むと未マップの mip で黒くなる。**

### 8.3 CVar / コマンド

| 名前 | 既定 | 中身 |
|---|---|---|
| `r.Streaming.Enabled` | 1 | 0 = 全 mip を求めるポリシー(同じ予約テクスチャ・非同期の経路で全 mip を読み、予算でも落とさない)。即座に効く |
| `r.Streaming.MipBias` | 0 | 要求 mip の補正(負 = 細かい側。-0.5 = 端数を細かい側へ四捨五入)。2026-11-28 に −0.5 → 0(§8.5 の末尾) |
| `r.Streaming.HiddenScale` | 0.5 | 視錐台の外・遮蔽されているインスタンスの要求に掛ける倍率(0.5 = 1 段粗く。1 = 見ない) |
| `r.Streaming.FramesForFullUpdate` | 5 | メッシュの見積もりを何フレームに分けて一巡するか(1〜8。1 = 毎フレーム全部) |
| `r.Streaming.LimitPoolSizeToVRAM` | 0 | 1 = プールの実効の上限を VRAM の空き(OS の予算 − ストリーミング以外の使用量 − 余裕 256 MB)で絞る |
| `r.Streaming.OcclusionHidden` | 1 | 箱が今フレームの Hi-Z に隠れているインスタンスを視錐台の外と同じ扱いにする(数フレーム遅れ) |
| `r.Streaming.DropCachedMips` | 0 | 1 = 要らなくなった mip をキャッシュとして残さない(§8.5) |
| `r.Streaming.DropDelayFrames` | 90 | 追い出しまでの遅延 |
| `r.Streaming.MaxUploadMBPerFrame` | 32 | 1 フレームの読み込み上限 |
| `r.Streaming.PoolSizeMB` | 1000 | 常駐タイルの上限(固定の予算。超える要求は目標を粗くして収める。§8.2「予算は 2 段」)。0 = 上限なし(OS の予算にだけ従う) |
| `r.Streaming.ForceTopMip` | -1 | 診断: 全テクスチャの要求を固定(-1 = 無効) |
| `r.Streaming.EstimateMode` | 1 | 見積もりの実装(§8.7)。1 = 密な番号の表 + チャンク並列、0 = 従来の逐次(要求ごとに表を引いて mip を求める)。結果は同じ = 比較・計測用 |
| `gpu.memory [N]` | — | 内訳の最後にストリーミングの統計(枚数・常駐タイル・ヒープ・直近の読み込み/追い出し・解放待ち) |

### 8.4 ビューモード 39 "Texture Streaming Mip"(要 `r.VisBuffer 1`)

切り替えは `viewport.viewmode 39`(`viewmode` というコマンドは無い = 「不明なコマンド」の警告だけで何も起きない。2026-09-29 の
切り替え不良の原因)。再検証済み(Sponza: 緑 = 適正 / 青 = 過剰 / 手前の床が赤 = mip 0 でも不足)。

スロットのマテリアルの先頭テクスチャ(慣例でアルベド)について、画素が要る mip(三角形の UV 面積 × テクスチャ寸法 / スクリーン面積 の
log2)と常駐 mip を比べる。緑 = 適正 / 黄 = 1 段不足 / 橙 = 2 段以上不足 / 水色 = 1 段過剰 / 青 = 2 段以上過剰 /
赤 = mip 0 でも解像度不足 / 灰 = 対象外。スロット → テクスチャは MeshletScene の並行配列(`SlotTexturesSrv`)。

Sponza の初回観察: 壁の大半が青(過剰)、床すれすれは赤。見積もりが UV 密度を知らず「UV 1 単位 = メッシュ全体」と仮定し、
巨大メッシュはカメラがバウンズの内側に入るため mip 0 を要求し続けるのが原因。

**ビューモード 44 "Mesh UV Density Accuracy"(2026-11-28。要 `r.VisBuffer 1`)**: 見積もりが使う cook の UV0 の密度(サブメッシュごとに 1 つ)と、
画素の三角形の実際の UV0 の密度(sqrt(UV 面積 / 物体空間の面積))を、mip の段数(log2)で比べる。緑 = 一致(±0.5 段)/ 水色 = 実際の方が
0.5〜1.5 段高い(見積もりが細かすぎる)/ 青 = 1.5 段以上 / 黄・橙 = 実際の方が低い(見積もりが粗すぎる)/ 灰 = 密度が不明。
`MeshletScene` がスロットごとの密度を `_slotUvDensity`(スロットテーブルと同じ index)に持ち、`DebugView.slang` の
`DebugMeshUvDensityColor` が読む。物体空間で比べる(インスタンスの拡大は入れない)。
- 実測(Venice c01): 一致 80.1% / 細かすぎ 0.5〜1.5 段 6.8% / 1.5 段以上 1.8% / 粗すぎ 0.1%(残り 11.2% は空など)。
  = **密度の代表値(面積の下位 10%)は、ほとんどの画素で実際の密度と合っている**。ビューモード 39 に出る 1〜2 段の過剰の主因ではない
  (残る候補: 箱の一番近い点までの距離を全体に使うこと・面の向きを見ないこと・MipBias −0.5)。

**ビューモード 45 "Primitive Distance Accuracy"(2026-11-28。要 `r.VisBuffer 1`)**: 見積もりが使う距離(スロットの箱 = サブメッシュの箱か
メッシュ全体の箱の、カメラに一番近い点まで)と、画素の三角形(重心)までの実際の距離を、mip の段数(log2)で比べる。緑 = 一致(±0.5 段)/
水色 = 実際の方が 0.5〜1.5 段遠い(見積もりが細かすぎる)/ 青 = 1.5 段以上 / 黄・橙 = 実際の方が近い(箱が形を包んでいない = 出てはいけない)。
スロットごとの箱は `MeshletSlotEstimateGpu`(密度と同じ表。32 B)。シェーダの式は `DistanceToOrientedBox` と同じ。

**ビューモード 39 の「要る mip」はサンプラの mip 選択に合わせる(2026-11-28)**: 1px あたりのテクセル数を、UV の画面微分の
「長い軸 ÷ 異方性の上限(`r.Material.MaxAnisotropy`)」と「短い軸」の大きい方で出す(それまでは三角形の面積比 = 縦横の平均で、
斜めの面で実際より細かい mip を「要る」と数えていた)。
- 実測(Venice c01・MipBias −0.5): 適正 4.7% / 1 段過剰 24.2% / 2 段以上過剰 32.9% / 不足 0.0%(古い基準では 9.7 / 26.3 / 25.7 / 0.0)。
  MipBias 0 の「1 段不足」は 0.4%(古い基準では 1.0%)。異方性 8 では 19.0 / 25.9 / 16.3 / 0.6。
- **ストリーミング対象の画素に絞ると、距離は 88.5% が一致(残り 11.5% は 1 段以内)、密度は 85.9% が一致**。「1 段過剰」「2 段以上過剰」の
  画素の 73〜76% は、距離も密度も一致している = このビューの「過剰」の大半は、見積もりの誤差ではない。
- 考えられる主因: **テクスチャは複数のインスタンスで共有され、常駐 mip は一番要求の強いインスタンス(一番近い所)で決まる**。遠いインスタンスの
  画素から見れば「過剰」だが、落とせない。ほかに面の向き(見積もりは正面を仮定)と MipBias −0.5。
- したがってこのビューの「過剰」の割合は、見積もりの良し悪しの指標にならない。指標にすべきは「テクスチャごとに、画面の全画素の要る mip の
  最小と、常駐 mip の差」(= GPU に聞く方式が出す値)。

**テクスチャごとの「画面が実際に要る mip」の計測(2026-11-28)**: `r.DebugView.StreamingEncode 1` で、ビューモード 39 が色の代わりに
画素ごとの「テクスチャの SRV 番号(R・G)と要る mip(B = 128 + (mip + 4) × 8)」を書く。`r.DebugView.StreamingTexture N`(0..7)で
マテリアルの N 枚目を選ぶ(スロットごとの表は 8 枚ぶん = `MeshletSlotTexturesGpu`)。8 枚のスクリーンショットをテクスチャごとに集計し
(細かい側から 8 画素目 = 1 画素の外れ値を避ける)、同じ実行の `gpu.memdump`(`textures[].srv`)の常駐 mip と比べる。直接写っている画素だけ・
1 視点 1 フレーム・UV0 の微分で出す(反射や影の中で読まれる分・先読みの分は入らない)。
- 実測(Venice c01・450 枚・キャッシュなし):

  | | 常駐 | 画面が要る量(理論値) | 写っていないテクスチャの常駐 | 写っているテクスチャ: 一致 / 1 段細かい / 2 段以上 / 1 段粗い |
  |---|---|---|---|---|
  | MipBias −0.5(既定) | 240.9 MB | 83.5 MB | 159 枚・50.9 MB(下限なら 10.1 MB) | 138 / 124(余分 94.8 MB)/ 27(22.2 MB)/ 2 |
  | MipBias 0 | 152.8 MB | 83.5 MB | 159 枚・37.8 MB | 191 / 73(39.8 MB)/ 14(14.2 MB)/ 13(不足 12.4 MB) |

- 3 視点(`Engine/Tools/MeshletBench/samples/ue_cameras_zen.json`。常駐 MB / 画面が要る量 MB / 不足の画素):

  | 視点 | MipBias −0.5 | MipBias 0 | 画面が要る量 |
  |---|---|---|---|
  | c01(運河・東西) | 240.9 / 不足 0.0% | 152.8 / 0.51% | 83.5 |
  | c02(運河・南北) | 398.7 / 0.00%(2 枚が数画素だけ 1 段不足) | 283.1 / 0.37% | 147.0 |
  | c03(俯瞰) | 164.9 / 0.00% | 116.9 / 0.00% | 54.3 |

  MipBias 0 で常駐は 29〜37% 減り、不足の画素は 0〜0.5%。どの視点でも、常駐は「画面が要る量」の 1.9〜2.2 倍(MipBias 0)・2.7〜3.0 倍(−0.5)。
- 既定の余分 157 MB の内訳: 写っているテクスチャの「1 段細かい」95 MB(MipBias −0.5 の半段がここに出る)・2 段以上 22 MB・
  写っていないテクスチャ(視錐台の外 = 1 段粗い先読み・遮蔽されている物)41 MB。

### 8.5 UV 密度(2026-09-29)

`MeshProduct::subMeshUvDensity`(Field 38。subMeshes と同じ index の並行配列)= サブメッシュごとの「物体空間 1 単位あたりの uv0 の単位数」。
`WriteMeshAssetFile` が `ComputeSubMeshUvDensity` で書く: 三角形ごとの sqrt(UV 面積 / 物体空間の面積) の**面積重み 10 パーセンタイル
(低密度側)**。見積もりは密度で**割る**(画面上の UV 1 単位 = 1/密度 物体単位)ので、密度が低い面ほど細かい mip が要る = 低密度側が
細かさ優先の安全側(最小値にしないのは UV が引き伸ばされた細い三角形 1 枚に引っ張られないため)。当初 90 パーセンタイル(高密度側)を
「安全側」としていたのは逆で、レビュー(2026-09-29 の P2)で修正した。`StaticMeshSubMesh` に足さないのは、取り込みソース(ZMGI)が
その構造体を生でコピーしていて全 FBX の再取り込みになるため。見積もりは「UV 1 単位 = maxScale / 密度 ワールド単位」で画面上の大きさを
出す(0 = 不明 → メッシュ全体の近似)。スキンメッシュは未対応(近似)。

Sponza の効果: 常駐 26.7 MB → 19.3 MB(MipBias 0 時)/ タイルヒープ 32 MB → 20 MB(分割配置)。残る「青」(過剰)は巨大な 1 メッシュの
バウンズ内にカメラがいて最近点距離が 0 になるため(サブメッシュ単位のバウンズが要る)。

**距離は箱で測る(2026-11-28)**: 見積もりの距離は「メッシュのローカルの箱をインスタンスの行列で置いたもの」の一番近い点まで
(`DistanceToOrientedBox`。`ZnCore/Math/BoxSphereBound.h`。回転 + 軸ごとの拡大なら正確・逆行列なし)。それまでは箱を包む球
(中心までの距離 − 半対角線 × 最大スケール)で測っていて、壁・床・建物のような細長いメッシュはカメラが球の内側に入り、離れていても
最高解像度を要求していた。メッシュの境界は `StaticMeshRenderResource::Bounds()`(`BoxSphereBounds` = 中心・箱の半分の大きさ・球の半径)で
取る。球の半径は今は箱を包む球(cook が頂点から求めた締まった半径は未実装)。
- 実測(Debug・Venice c01・1920x1080・AA なし・上限なし・静止 1 視点): 常駐 1,068 MB → 805 MB(MipBias −0.5 のまま)。全 mip 常駐の画との差は
  変わらない(8/255 超 0.065% = 基準との差の下限)。MipBias 0 にすると 533 MB で、画の差も同じ。
- ビューモード 39 の「不足」の画素(画面比): 箱にした後は MipBias −0.5 / 0 で 0.0%、+0.5 で 1.4%、+1.5 で 5.8%(球のときは +0.5 で 0.1%、
  +1.5 で 3.3%)= 球が持っていた余分な余裕が減り、MipBias 0 が「不足なし」の境目になった。**この時点では MipBias の既定(−0.5)は変えていない**
  (1 視点の結果。他の視点・動くカメラで確かめてから)。
- 残る過剰: 1 メッシュの中の遠い部分(サブメッシュ単位の箱が要る)・遮蔽・面の向き・UV 密度の下位 10% の採用。

**視錐台の外は 1 段粗く要求する(2026-11-28)**: インスタンスの箱(ワールドの軸平行の箱へ広げたもの)がビューの視錐台(ジッタ無しの
行列)に掛からなければ、画面上の大きさに `r.Streaming.HiddenScale`(既定 0.5 = 1 段。1 = 見えているかを見ない。下限 0.0625)を掛ける。
- **切り捨てない**: 要求を 0 にすると、振り向いた瞬間に最小の mip が写る。1 段粗いだけなら、写るのは「1 段粗い」までで、1 段読めば
  追いつく。外のインスタンスも映り込み(反射・影のアルファ)では読まれる。
- 判定は保守的(掛かっていないのに「見えている」と答えることはあるが、逆は無い)。遮蔽(他の物の裏)は見ない。
- 複数のビューはテクスチャごとに最大を取るので、どれか 1 つのビューで見えていれば細かい側が残る。常駐要求(`RequestFittedResidency`)の
  見積もりも同じ式を通る。
- 実測(同じ条件): 常駐 805 MB → 509 MB(MipBias −0.5)。全 mip 常駐の画との差は 0.065% のまま、ビューモード 39 の「不足」は 0.0%。
  既定の上限 1000 MB に収まり、上限で諦める量は 0(入れる前は 994 MB・諦め 74 MB)。
- **この時点では MipBias は −0.5 のまま**(後で 0 にした。この節の末尾): MipBias 0 では 325 MB まで減るが、「1 段不足」が 0.7% 出る(係留用の杭など)。見えているインスタンス
  自身の見積もりが 1 段足りない場合があり、入れる前は画面外の同じメッシュが細かい mip を要求して隠していた。

**密度はテクスチャを読む UV ごと・距離はサブメッシュの箱(2026-11-28)**: cooked メッシュは UV0 と UV1 の密度を別々に持ち
(`subMeshUvDensity` / `subMeshUv1Density`)、サブメッシュごとの箱も持つ(`subMeshBounds`)。マテリアルの product はテクスチャごとに
「読む UV の出どころ」を持つ(`MaterialProductTexture::uvSetMask`。`VertexColorUv1.md` §2.5)。見積もり(`EstimateSubMesh`)は:
- 密度: UV0 だけで読むテクスチャは UV0、UV1 だけなら UV1(メッシュに無ければ UV0)、両方 / メッシュの UV でない / 不明は低い方。
- 距離と視錐台: サブメッシュが 2 つ以上あるメッシュは、サブメッシュの箱で取る(1 つならメッシュ全体と同じ)。
- 実測(同じ条件・新しい cooked): 常駐 509 MB → 241 MB(MipBias −0.5)。全 mip 常駐の画との差 0.068%(下限 0.065%)、ビューモード 39 の
  「不足」0.0%。同じ 450 枚の比較対象は 218 MB。MipBias 0 は 153 MB だが「1 段不足」が 1.0% 出る = この時点では既定は −0.5 のまま。
- 原因だったもの: UV1 がライトマップ用のメッシュで、UV1 の密度(潰れた面を含む)が UV0 で読むテクスチャの要求に使われていた。
- 診断: `r.Streaming.TrackRequesters 1` + `gpu.memdump` の `textures[].requester`(`GpuMemoryView.md` §4)で、テクスチャごとに
  一番細かい要求の出どころ(メッシュ・距離・使った密度・`uvSetMask`・サブメッシュの箱か・視錐台の内外)が読める。
- 残り: 面の向き・UV 密度の下位 10% の採用。
- **マテリアルが UV に掛けている倍率(タイリング。2026-11-29)**: マテリアルのコンパイラ(`MaterialTextureUvScale`)が、テクスチャを読む UV の式が
  「メッシュの UV × 定数 / スカラのパラメータ(+ ずらし)」の形ならその倍率を求め、product のテクスチャ欄へ書く(`uvScale` = 定数の部分、
  `uvScaleParamOffset` = 掛かるスカラのパラメータ 1 つのブロック内の位置)。結線(`ApplyBlockDerivedFields`)が焼いたブロックから値を読んで
  実効の倍率にし(インスタンスの上書きに追従。1/64〜64 倍で頭打ち。壊れた値は 1)、逆数を `MeshMaterialBinding::streamingTextureInvUvScales` に
  持つ。見積もりは「メッシュの UV 1 単位が画面上で何ピクセルか」にこれを掛ける = 4 倍にタイリングしたテクスチャは 2 段粗い mip で足りる
  (それまでは倍率を知らず、タイリングしたテクスチャを細かく持ちすぎ、引き伸ばしたテクスチャは不足していた)。デカールも同じ。
  - **粗い側へずれうるものは倍率 1(入れる前と同じ)へ倒す**(2026-11-29 のレビューで直した。最初の版はパラメータを今の値で定数へ畳み、
    ベクタは成分の最大を取っていた = インスタンスが値を下げたとき・成分ごとに倍率が違うときに、入れる前より粗くなった):
    - 位置で持てないパラメータ: ベクタ(成分の取り出しを含む。成分ごとに倍率が違いうる。異方性フィルタでは小さい側の成分が mip を
      決める)・割り算の係数・2 つ目のパラメータ・積や商の中のパラメータ。位置で持つのは「UV に直接掛けたスカラのパラメータ 1 つ」だけ。
    - 関数・条件・Custom ノード・UV 同士の積・係数が和。UV に依る式どうしの足し算と引き算(UV×4 − UV×3 は 1 倍)。
    - 同じテクスチャを複数の倍率で読むとき: どちらも定数なら小さい方(大きく写る読み方)。パラメータの倍率が混ざると、どちらが小さいかは
      インスタンスの値で変わるので、定数の側と 1 の小さい方。
    - 残る制約: 「倍率 1」は入れる前と同じなだけで、実際の倍率が 1 未満(引き伸ばし)なら不足する。ワールド位置から作る UV は対象外。
      実行時に値を書き換える動的インスタンスは、ブロックを焼き直したときに追従する。
  - 結線の換算(倍率 → 逆数・パラメータの読み取り・壊れた値と頭打ち)は `MaterialStreamingInvUvScale`(`MaterialStreamingUvScale.h`)。
    `uvScaleParamOffset` がブロックの外を指す product は読み込みで弾く(`ResMaterial`)。
  - ビューモード 39(と数値の書き出し)も同じ倍率を「要る mip」に入れる(スロットの表の語の上位 8 bit に符号化。入れないと、
    タイリングしたテクスチャを見積もりが正しく粗くしたときに「不足」と数えてしまう)。診断は `requester.uvScale`。
  - **MaterialProduct の版が変わる = cooked の作り直しが要る**(テクスチャ欄 56 → 64 B)。
  - 実測(Venice・再 cook `a122_uvscale`・キャッシュなし・MipBias 0): 倍率が付いたのは 2 枚だけ(`t_asphalt_01_01_r`・`t_Noise_01_01_n`。
    どちらも 5 倍)。c01 148.0 → 145.5 MB、c02 271.9 → 269.9 MB。厳しい基準の不足は 6.18% / 4.16% のまま。`t_asphalt_01_01_r` は
    mip 0 → 2(比較対象は 5)。この場面では効果が小さい = Venice のマテリアルはほとんどタイリングしていない。

**遮蔽されているインスタンスも粗く要求する(2026-11-28。`r.Streaming.OcclusionHidden`、既定 1)**: 視錐台の内側でも、箱(バウンディング
ボックス)が主ビューの今フレームの Hi-Z に隠れているインスタンスは、視錐台の外と同じ倍率(`r.Streaming.HiddenScale`)で粗く要求する
(倍率は 1 回だけ)。
- 作り方: `MeshletInstanceVisibilityPass` が、今フレームの Hi-Z を書いた後に、インスタンスごとに箱の 8 隅(ローカルの AABB を行列で
  置いたもの。スキンは境界球を包む立方体)を投影して Hi-Z と比べ、「判定して隠れていたインスタンスのスロットのビット」を計算パスで作る
  (`Passes/MeshletInstanceVisibility.slang`。判定の式はクラスタの箱の遮蔽と同じ `ComputeHzbProbeFromPointBounds`・画面にかかる部分だけで
  判定)。`MaxFramesInFlight` 遅れで読み戻して `ViewState::instanceVisibility` へ展開する(bit = `MeshHandle` の index。ビューごと)。
  `RenderViewport` が `TextureStreamer::AccumulateView` へ渡す。
- **判定の単位を箱にした(2026-11-29)**: 初版は「カリングの後に 1 クラスタも描かれなかったインスタンス」(可視リストの走査)だった。
  比較対象のエンジンの同じ設定の説明(コンポーネントのバウンディングボックスが遮蔽されているとき)に合わせて、インスタンスの箱の判定に
  変えた。箱が見えていれば、中のクラスタが全部隠れていても「見えている」扱い(初版より粗くする物が少ない側)。パスの起動数は
  可視リストの容量ぶん → インスタンス数ぶんに減った。Hi-Z が無いフレーム(`r.VisBuffer.Occlusion 0`)は積まない。
  箱の全部が画面の外・カメラの後ろへ回る隅がある・Hi-Z が粗すぎる物は判定しない(= 見えている扱い)。
- 情報が無いもの(メッシュレットの経路に載らないインスタンス・写した後に増えたスロット・写した時点で空きだったスロット・
  `r.VisBuffer 0`)は「見えている」扱い。ビットの意味を「1 = 判定して隠れていた」にしてあるので、判定しなかったスロットは 0 = 見えている
  (最初の版は「1 = 隠れていない」で、写した時点で空きだったスロットに後から入った新しいインスタンスが、数フレーム「隠れている」と
  読まれて粗く要求された。2026-11-29 のレビューで直した)。
  先読み(`PrefetchView`)は、まだ描いていないビューなので使わない。
- 遅れ: 見えるようになってから数フレームは粗いまま(切り捨てないので要求は残る)。スロットの使い回しで、数フレームだけ前の持ち主の
  ビットを読むことがある(同じく 1 段のずれ)。
- 実測(初版 = クラスタ単位。Venice・キャッシュなし・MipBias −0.5): c01 240.9 → 232.3 MB、c02 398.7 → 376.2 MB(不足の画素 0.00% のまま)。
  c02 の要求元の内訳は、視錐台の内側で見えている 247 枚・視錐台の外 149 枚・視錐台の内側で遮蔽 48 枚。
- 実測(箱の判定。Venice・キャッシュなし・MipBias 0・異方性 8): c01 152.8 → 142.6 MB、c02 283.1 → 263.6 MB(厳しい基準の不足は
  6.18% / 4.16% のまま)。c01 の 142.6 MB は初版と同じ値。
- 古い判定を使い続けない: 展開はメッシュレットの経路を通るフレームでしか呼ばれないので、渡す側(`RenderViewport`)が最後に展開した
  フレームを見て、8 フレーム更新が無ければ渡さない(= 全部見えている扱い)。
- GPU 時間(Venice・Profile・1 回の実行で 400 フレームごとに切り替え): c01 −0.00 / c02 −0.02 / c03 −0.01 ms = 測定の揺れの中
  (初版は +0.04〜0.06 ms)。
- テスト: `MeshletHybridTwoPhaseTest.InstanceVisibilityMarksOnlyInstancesWhoseBoxIsHidden`(壁の後ろの物だけが「隠れている」になる・
  壁の陰から出た物は「隠れていない」になる・読み戻しは `MaxFramesInFlight` 後にだけ展開)。判定を常に「隠れていない」に壊すと落ちることを確認済み。
- 比較対象のエンジンの同じ設定は、公式文書で「テクスチャを参照するコンポーネントが不可視(= バウンディングボックスが遮蔽されている)とき、
  必要な解像度に掛ける倍率。最大解像度で頭打ちにする前の解像度にだけ掛ける」と説明されている。Zen も倍率を画面上の大きさに掛けてから
  mip を求めるので、頭打ちとの順序は同じ。
- **効果が小さい理由**: 大きく余っているテクスチャ(c02 の Cornice・Stairs など「3 段以上細かすぎる」)の要求元は、遮蔽されておらず
  実際に描かれていた。運河沿いの壁や装飾を視線とほぼ平行に見ていて(斜めの面)、異方性なしのサンプラ(計測時の `r.Material.MaxAnisotropy` は 1)が
  粗い mip を選ぶぶんが「要る mip」との差になっている。見積もりは面の向きを見ない。
- **`r.Material.MaxAnisotropy` の既定を 8 にした(2026-11-28)**: 見積もりを面の向きに合わせるのではなく、持っている mip を GPU が使う側へ
  寄せる。比較対象のエンジンも、最高品質の既定は 8 で、ストリーミングは異方性の設定を見ない(1 と 8 で 595 枚の常駐 mip が全部同じ)。
  画: 1 と 8 で 8/255 超の画素が c01 7.1%・c02 4.7%(斜めの面の模様が出る)。GPU の時間: 同じ実行の中で 400 フレームごとに切り替えて
  +0.107 / +0.102 / +0.114 ms(c01 / c02 / c03。Profile・1920x1080・全体 9〜12 ms)。常駐量は変わらない(見積もりは同じ)。
  上の「画面が要る量」の計測値は異方性 1 のときのもの(8 で測り直すと要る量は増える)。
- **異方性 8 では、厳しい基準の不足が増える(2026-11-28。いったん MipBias を −0.5 へ戻し、下の画の基準で測ってから 0 にした)**: 異方性ありのサンプラは縮みの少ない向きに合わせて細かい mip を読むので、
  「要る mip」が異方性なしのときより細かくなる。同じ計測(数値の書き出し)で、不足の画素は:

  | 視点 | MipBias −0.5 | MipBias 0 |
  |---|---|---|
  | c01 | 0.55%(1 段不足 53 枚・2 段不足 8 枚) | 6.18%(1 段不足 83 枚) |
  | c02 | 0.16%(1 段不足 40 枚・2 段不足 8 枚) | 4.16%(1 段不足 41 枚) |

  異方性なしで測った「MipBias 0 で不足 0.5% 以下・常駐 3 割減」は、今の既定には当てはまらない。−0.5 でも 0.2〜0.6% の画素が不足している
  (異方性 1 のときは 0.0%)= 異方性の既定を 8 にしたことで、見積もりの粗い側の誤差が画に出るようになった。原因の候補(未確認):
  見積もりは「カメラからの距離」で画面上の大きさを出すが、透視投影では画面の端ほど同じ距離でも大きく写る(視線の軸からの角度 θ に対して
  1/cos θ 〜 1/cos² θ)。面の向きを見ないこと・UV 密度の代表値(下位 10%)より密度の低い面。
- **透視投影の補正(試して外した。2026-11-29)**: 不足の画素は画面の端に偏っていた(MipBias 0・c01: 視線の軸から
  0〜20° で 0.2〜0.4%、20° より外で 7〜8%。足りない量は 0.1〜0.5 段)。カメラから距離 d・軸から角度 θ の点は、画面上で最大 f / (d cos² θ) に
  写る。画面に写る物にだけ、箱の一番近い点(1/d)と 8 つの角(1 / (d cos² θ)。θ は視錐台の隅で頭打ち)の大きい方を使う補正を
  CVar(`r.Streaming.PerspectiveCorrection`)で試した。
  - 実測(Venice c01・異方性 8・キャッシュなし。同じ計測の「画面が要る量」は 330.8 MB):

    | | MipBias −0.5 | MipBias 0 |
    |---|---|---|
    | 補正なし | 232.3 MB・不足 0.55% | 142.6 MB・不足 6.18% |
    | 補正あり | 488.4 MB・不足 0.05% | 306.8 MB・不足 0.07% |

  - 外した理由: 厳しい基準の不足はほぼ消えるが、常駐が倍以上になる(箱の中で一番きつい角に箱全体を合わせるので、壁・地面のような
    大きな箱ほど過大)。補正なしでも画の差は下のとおり小さく、比較対象のエンジンも厳しい基準の不足を許している。コードと CVar は消した
    (下の表で「不足のほぼ無い設定」と呼ぶ基準の画は、この補正 + MipBias 0 で撮ったもの)。
- **`r.Streaming.MipBias` の既定を 0 にした(2026-11-28)**: 上の「不足の画素」は厳しい基準(GPU の mip 選択が要る mip の切り捨て > 常駐 mip =
  トライリニアの細かい側の mip が無い。足りない量は 0.1〜0.5 段)。画で見ると差は小さい: ベースカラーの表示(ライティングなし)で、
  不足のほぼ無い設定(透視投影の補正 + MipBias 0)の画に対して 8/255 を超えて違う画素は

  | 中心からの角度 | MipBias −0.5(232 MB) | MipBias 0(143 MB) | MipBias +0.5 |
  |---|---|---|---|
  | 0〜30° | 0.00〜0.01% | 0.01〜0.06% | 0.02〜0.07% |
  | 30〜40° | 0.01% | 0.05% | 0.12% |
  | 40〜55° | 0.04% | 0.13% | 2.18% |
  | 全体 | 0.01% | 0.07% | 0.56% |

  比較対象のエンジン(MipBias 0・同じ 450 枚で 166 MB)を似た測り方(ライティングなしの表示で、既定 対 全 mip 読み込み)で測ると 0.10%・
  画面の端への偏りなし(1 段粗くすると 1.23%・端で 1.95%)。常駐量と画の差は同じ程度の大きさ。
  **限界(確かめていないこと)**: 基準の画が違う(Zen = 不足のほぼ無い設定の画、比較対象 = 全 mip 読み込みの画。Zen の全 mip の画は下の理由で
  基準に使えない)・比較対象の画は 2 回撮ると 7.9% の画素が変わり、安定した 38.7% の画素だけで数えた・c01 の 1 視点・動くカメラは未確認。
  RenderCheck の `texture-streaming`(ビューモード 39 の「不足」≤ 1%)は、厳しい基準なので MipBias 0・異方性 8 では超える見込みが高い
  (未実行。しきい値は緩めない = シナリオの条件か既定のどちらを直すかは未決定)。
  **厳しい基準を比較対象に当てる(2026-11-29・間接の測定)**: 比較対象の「不足」の表示モードは、ゲーム実行でもエディタでも全画素が未定義になり
  使えなかった。代わりに Zen の数値の書き出し(画素ごとにサンプラが要る mip・異方性 8)へ、比較対象の memreport の常駐 mip をテクスチャごとに
  当てて数えた(c01・同じ 450 枚。前提 = 同じ場面・同じカメラなら画素が要る mip は同じ。マテリアルでの使い方が違いそうな 2 枚
  `t_asphalt_01_01_r` / `t_Noise_01_01_n` は除く。含めると比較対象は +9 ポイント)。

  | | 常駐 | 不足 1 段以上 | 2 段以上 |
  |---|---|---|---|
  | 比較対象・既定(キャッシュあり) | 218 MB | 13.9% | 1.6% |
  | 比較対象・キャッシュなし | 166 MB | 23.9% | 1.8% |
  | 比較対象・隠れた物の倍率 1(粗くしない) | 206 MB | 6.4% | 0.6% |
  | Zen MipBias 0 | 143 MB | 7.0% | 0.07% |
  | Zen MipBias −0.5 | 232 MB | 0.6% | 0.03% |

  = 比較対象も厳しい基準では不足を許している(既定で 1% を大きく超える)。Zen の MipBias 0 は、比較対象の「隠れた物を粗くしない」設定と同じ水準。
  比較対象の既定では、画面に写っている面のテクスチャも 1 段粗い物が多い(倍率 1 にすると 23.9% → 6.4%)。仮想ジオメトリを切っても同じ(164 MB・24.7%。592 枚中 555 枚が同じ mip)= その GPU カリングのせいではない。
  理由は未確認。
  注意: `r.Streaming.ForceTopMip 0` の画は、どの設定とも 0.66% 違う(ストリーミングと関係のない差。原因未調査)= 画の比較の基準に使わない。

**カメラを飛ばしたときの追従(2026-11-29。Venice・Profile・c01 → c02 → c01 → c03 → c01。OS のファイルキャッシュは温まった状態)**

| | c01 → c02 で読む量 | 落ち着くまで | 戻ったとき(→ c01) | 離れた後の常駐 |
|---|---|---|---|---|
| Zen 既定(キャッシュあり・92 fps) | 185 mip・+161 MB | 18 フレーム・0.19 秒 | 読み直し 4 mip・0.01 秒 | 残す(145 → 306 → 314 MB。上限 1000 MB) |
| Zen `r.Streaming.DropCachedMips 1` | 198 mip | 8 フレーム・0.10 秒 | 40 mip・0.03 秒 | c01 へ戻ると 145.5 MB(飛ぶ前と同じ)・c03 で 116.7 MB |
| 比較対象 既定(約 50 fps) | 190 枚前後・+95 MB | 0.31 秒で 0%・0.47 秒で 37%・0.90 秒で 80%・2.0 秒で 100% | 0〜4 枚 | 残す(348 → 443 MB) |

- Zen は飛んだ先のテクスチャを 0.1〜0.2 秒で読み終える(比較対象は 1 秒前後)。行ったり来たり(flips)は 0。キャッシュなしでは離れた分が
  解放され、行き来しても常駐量は増え続けない。
- 比較対象の測り方: 飛んだ後に 1 回だけテクスチャの一覧を出して常駐の寸法を読む(一覧の出力が 1 フレームを 0.1 秒止めるので、連続では
  採らない。採る時刻を変えた実行を 6 回)。エディタの実行ファイルのゲーム実行なので、パッケージ版より遅い可能性がある。
- 確かめていないこと: 冷えたディスクからの読み込み・読み込み中のフレーム時間の跳ね・歩く速さでの連続移動。
- 自動テスト: `TextureStreamerEstimateTest.CameraJumpStreamsInQuicklyAndReleasesWhatIsNoLongerNeeded`(合成の場面。飛んだ先が
  「mip の段数 + 12」フレーム以内に読まれる・キャッシュありは落とさず戻っても読み直さない・キャッシュなしは離れた分が解放されて常駐量が
  飛ぶ前と同じへ戻る・行き来で増えない)。正常時は 5〜9 フレーム(上限 15)、1 フレームの読み込み上限を 1 MB に絞ると 18〜23 フレームで
  落ちることを確認済み。転送は非同期で数フレーム揺れるので、場面を小さくすると正常と異常が区別できない(最初の版はそれで不安定だった)。

**動き続けたときの追従(2026-11-29。Venice・Profile。c01 → c02 → 運河沿い 77 m → c04 → 同じ道を戻る 267 m。カメラは壁も通り抜ける)**

測り方: 決まった経路を `camera.set` で進め、`stats.TextureStreaming 1` の毎フレームの行と、経路の途中 8 か所のビューモード 39 の画
(不足の色の画素の割合)を読む。速さは 60 fps 換算 20 m/s(実時間では約 30 m/s = 車の速さ)と 4 m/s(実時間 6.4 m/s = 走る速さ)。

見つかった問題と対応:

1. **上限が埋まると読み込みが「1 フレーム 4 段」に詰まる**(直した): 動き始めて 2 秒でプールが 1000 MB まで埋まる(通り過ぎた物が
   キャッシュとして残る)。その後は場所を空けるための追い出しが 1 フレーム 4 枚までだったので、読み込みもその数に詰まり、曲がった直後の
   地点で不足が 51%(2 段以上 41%)になった。追い出しを「上限を超えている分 + 読めなかった分(1 フレームに読める量まで)」ぶん・
   1 フレーム 64 枚までにした → 同じ地点で 4.0%(2 段以上 0.0%)。フレーム時間は変わらない(中央値 10 ms・最大 26〜32 ms)。
2. **OS の VRAM 予算を超えたフレームがあった**(観察。原因は未確認・対策は opt-in・実機では再現待ち): 1 回の実行で、使用 7229 MB /
   予算 6708 MB になり、キャッシュを一斉に落として読み直して 789 ms のフレームが出た(その実行だけ。OS の予算は他のプロセスで変わる)。
   超えた原因がストリーミングのキャッシュだとは示せていない(下の「ストリーミング以外が 6 GB」を参照)。
   `r.Streaming.LimitPoolSizeToVRAM 1` で、プールの実効の上限を「`r.Streaming.PoolSizeMB` と、OS の予算 − ストリーミング以外の使用量 −
   余裕 256 MB の小さい方」にする(`PoolCapWithinOsBudget`。下げるのはすぐ・上げるのは 1 フレーム 2 MB)。超える前にキャッシュの追い出しと
   目標の調整で収める狙い。常駐要求の受け入れ(`ResidencyBudgetBytes`)も同じ絞った上限で判定する(設定の上限のまま受け入れると、
   受け入れた分だけで絞った上限を超え、決定が残りを mip tail まで粗くする。2026-11-29 のレビューで直した)。
   **分かっている穴(未対応)**: (a) 上限が縛るのは論理の常駐量で、解放待ちのタイルとヒープの中の空きは入らない(物理のヒープは上限より
   大きくなりうる。余裕 256 MB で吸収できる保証は無い)。(b) 空のタイルヒープを返した直後の数フレームは、OS の使用量にまだそのヒープが
   入っているので「ストリーミング以外」が大きく出て、上限が誤って下がる(戻りは 2 MB/フレーム)。(c) 余裕が固定値なので、予算の小さい
   機種では上限が mip tail の合計を下回って全部が最粗になりうる(下限は 1 タイル)。**既定は 0**(比較対象のエンジンの同名の設定と同じ既定 = 絞らない。VRAM の少ない機種の設定で 1 にする)。
   **同じ状況を再現できておらず、実機での効果は未確認**(計算は単体テスト。診断は `effectivePoolLimitBytes` と統計の行の `cap`)。
   このとき「ストリーミング以外」が 6 GB を超えていた理由(起動直後の c01 は 3.1 GB)は調べていない。
3. **プールが要求より小さいと、落としてすぐ読み直す**(残っている): プール 400 MB・車の速さで、行ったり来たりが 800 フレームで
   2081 回(読んだ mip の半分以上が読み直し)。フレーム時間には出ない(最大 30 ms)が、ディスクの読み込みは無駄になる。追い出す前の
   待ち(`kPoolPressureMinWaitFrames` 8)を 30 にすると 298 回に減るが、同じ地点の不足が 2 段以上 1.2% → 48% に増えたので採らなかった。

直した後の実測(不足は 1 段以上 / 2 段以上の、8 か所の最大):

| 速さ・プール | 読んだ mip | 行ったり来たり | フレーム時間 中央値 / 最大 | 移動中の不足の最大 | 止まった後 |
|---|---|---|---|---|---|
| 車・1000 MB | 2603 | 200 | 10 / 26 ms | 12.9% / 0.3% | 9.5% / 0.1% |
| 車・400 MB | 3703 | 2081 | 10 / 30 ms | 47.3% / 1.2% | 9.8% / 0.1% |
| 走る・1000 MB(直す前) | 2882 | 19 | 10 / 28 ms | 13.1% / 0.1% | 9.8% / 0.1% |
| 走る・400 MB(直す前) | 4793 | 842 | 10 / 26 ms | 14.4% / 1.9% | 10.0% / 0.2% |

- 走る速さなら、直す前でも不足は 1 段以上で 15% 以下・2 段以上はほぼ 0。車の速さで上限が埋まった状態が問題だった。
- プールが場面の要求より小さい(400 MB)と、1 段の不足が広く出る(目標を上限に収めた結果 = 設計どおり)。
- 確かめていないこと: 冷えたディスク・比較対象のエンジンの同じ経路・VRAM の少ない機種・ビューモード 39 を切った状態のフレーム時間。
- 自動テスト: `TextureStreamerTest.CacheEvictionKeepsUpWhenManyTexturesAreRequestedAtOnce`(上限がキャッシュで埋まった状態で 24 枚を
  一度に要求 → 19〜20 フレームで読み終える。追い出しを 4 枚に戻すと 36 フレームで落ちる)・`TextureStreamerPoolCap.FollowsTheOsBudgetHeadroom`。

**見積もりを数フレームに分ける(2026-11-29。`r.Streaming.FramesForFullUpdate`、既定 5 = 比較対象のエンジンの同名の設定と同じ)**:
メッシュのインスタンスの見積もり(`AccumulateView`)は、1 フレームに「インスタンスの番号 % N == 今の区画」のインスタンスだけを見る。
テクスチャごとに区画ごとの要求(`Entry::sliceTop` / `slicePpu`)を持ち、区画を見積もったフレームに上書きする = 各インスタンスの要求は
N フレームぶん残る。決定(`BeginFrame`)は全区画と、その場の要求(デカール・`RequestByScreenSize`)を合わせる。
- 一巡した後の要求は、分けないときと同じ。カメラが動いてから要求が変わるまで最大 N フレーム遅れる(視錐台・遮蔽の判定も、その
  インスタンスを見積もったフレームのもの)。区画数を変えると全区画を消して最初から(一巡するまで要求が欠ける。落とす側は遅延と
  キャッシュが吸収する)。`r.Streaming.TrackRequesters 1` の間は 1 として動く(診断は全インスタンスを見る)。先読み(`PrefetchView`)と
  デカールは分けない。ビューを描かないフレームがあると、そのフレームの区画の要求は次の一巡まで欠ける。
- **分かっている制約(未対応)**: 区画は全体で 1 本(描画フレームごとに進む)なので、毎フレーム描かれないビューは一部のインスタンスしか
  見積もらない。1 回だけ描くビュー(サムネイルなど)は 1/N、N の倍数の周期で描くビューは毎回同じ区画に当たって残りが一度も
  見積もられない(他のビューが要求しない限り mip tail のまま)。そういうビューが実際にあるか・画に出るかは未確認。
  また、振り向き・遮蔽の解除・新しいインスタンスで「細かい mip が要るようになった」側の要求も最大 N−1 フレーム遅れる
  (実測は読み込みが支配する瞬間移動だけ。1 段の差が見える場面は測っていない)。
- 区画ごとのインスタンスの一覧は使い回す: 作ったときの `MeshFeature`・その `InstanceSetVersion`(インスタンスを足す・外すたびに変わる。
  値はプロセス全体で一意)・区画数が同じ間は作り直さない。遮蔽のビットは、一覧に持たせたハンドルの番号で見積もりの中から引く。
  最初の版は毎フレーム全インスタンス(Venice で 44,287 個)を数えて区画を選んでいて、それが 283 µs = 見積もり本体(186 µs)より高かった。
  シーンが複数あって毎フレーム交互に来ると毎回作り直しになる(分ける前と同じ手間)。
- 実測(Venice c02・Profile・静止・インスタンス 44,287 個・テクスチャ 450 枚):

  | | 見積もり | 決定 |
  |---|---|---|
  | 分ける前(毎フレーム全部・毎フレーム数え直す) | 0.97 ms | 0.11 ms |
  | 毎フレーム全部(`FramesForFullUpdate 1`)・一覧を使い回す | 0.56 ms | 0.08 ms |
  | 5 フレームで一巡(既定)・毎フレーム数え直す | 0.52 ms | 0.12 ms |
  | 5 フレームで一巡(既定)・一覧を使い回す | 0.19 ms | 0.07 ms |

  瞬間移動(c01 → c02)の追従は 9 → 10 フレーム・0.12 → 0.10 秒(差は揺れの中)。行ったり来たりは 0。
- テスト: `TextureStreamerEstimateTest.EstimateIsSpreadOverFramesAndKeepsEachRequestUntilRevisited`(1 フレーム目は一部だけ・一巡後は
  分けないときと同じ・その後も毎フレーム同じ。並列と逐次)。`EstimateFollowsInstancesAddedAndRemovedAfterTheFirstEstimate`(一覧を作った
  後に足したインスタンスに要求が付く・外したインスタンスの要求が消える・2 つの `MeshFeature` を交互に渡す。区画 1 と 4)。Debug では
  一覧の長さの合計がインスタンス数と一致するかも assert する(版を進め忘れた増減の経路を拾う)。見積もりの式を見る既存のテストは、
  fixture が 1 に固定する。

**比較対象が最高解像度で持ち、Zen が粗く持つテクスチャ(2026-11-29。c01・11 枚)**: (1) デカールの 5 枚 = Zen の不具合(デカールが
要求を出していなかった。直した = `Decal.md` §3.4)。比較対象は参照元が分からないテクスチャとして最高解像度で持つ。(2) 遠景用の建物
(プロキシ)の 6 枚 = 比較対象はそのテクスチャグループの 10 枚すべてを距離に関係なく最高解像度で持つ(88 MB)。Zen は距離と UV 密度から
mip 1〜2(厳しい基準で 2 段以上の不足はほぼ無い)= 合わせない。

**要らなくなった mip はキャッシュとして残す(2026-11-28)**: プール上限(`r.Streaming.PoolSizeMB`)があり、OS の VRAM 予算内なら、
目標より細かく常駐している mip を落とさない(`r.Streaming.DropDelayFrames` は使わない)。空いているプールを使わずに、振り向き・行き来の
たびに読み直すのをやめる。
- **落とすのは場所が要るときだけ**: 読みたい mip がプールに入らない / 常駐が上限を超えているときに、要らなくなってから長いもの
  (`coarserFrames` の大きい順。同じなら大きいもの)から、足りる分だけ落とす(それまでの「上限に空きが無い」の経路。1 フレームの枚数は当初 4、2026-11-29 から 64)。
- **OS の予算を超えている間は残さない**(予算の真実は OS 側。§4)。プール上限なし(0)のときも残さない(天井が無いので、遅延後に落とす)。
- `r.Streaming.DropCachedMips 1` = 残さない(遅延後に落とす)= 常駐が「今要る量」になる。見積もりの精度を測るとき・他との比較用。
- 統計とダンプ: `cachedBytes`(目標より細かく常駐している量。常駐の内数)と `keepCachedMips`。**走り回るとプールが上限まで埋まるのが
  正常**なので、「今要る量」は 常駐 − `cachedBytes` で見る。キャッシュは `unsettledTextures` に数えない(待っても落ちない)。
- 実測(Venice c01。前 → 後ろを 300 フレーム → 前): 戻ったときに読み直す量は、残さない設定で 47 枚・27 MB、残す設定で 0。
  画はどちらも同じ(視錐台の外は 1 段粗いだけなので、この視点では差が見えない)。常駐は 285 MB(うちキャッシュ 44 MB)対 241 MB。

### 8.6 残り(順番の目安)

1. **全 mip が要ると分かった時点での先読み**: 今は Unclamped の要求がバインド時に届く(非同期だが、表示は 1〜数フレーム遅れる)。
   コンポーネントの参照の種類(密度マップ等)から、ロード要求の時点で全 mip の非同期読み込みを始める。
   (`r.Streaming.Enabled 0` は段階 5 で「同じ経路・非同期で全 mip を求めるポリシー」になり、同期の補いは無くなった。)
2. **サブメッシュ単位のバウンズ**: 巨大メッシュの過剰(青)の解消。→ 実装済み(§8.5。2026-11-28)
3. **マテリアルの UV 倍率**: マテリアル cook でテクスチャごとの UV 変換(タイリング係数)を記録して見積もりへ掛ける。 → 実装済み(§8.5。2026-11-29)
4. **先読みとゲート**: シーケンスのカメラ軌道の先読み・暗転明けのゲート API・カメラカットでの優先度引き上げ。
5. **Virtual Texture**(§7)。

### 8.7 見積もりの実装: 密な番号の表 + チャンク並列(2026-10-13)

`AccumulateView` は全インスタンス × サブメッシュ × テクスチャ(最大 8)を回す(Venice c01 で 4.4 万インスタンス・5.9 万サブメッシュ)。
従来は要求 1 回ごとに `_entries`(unordered_map。Entry 1 件 約 3 KB)を引き、`log2` で mip を求めて `requestedTop` の最小を書いていた
(逐次・描画スレッド)。今の既定(`r.Streaming.EstimateMode 1`)は次の形。

- **密な番号**: ストリーミング中のテクスチャに 0.. の番号を振り、SRV → 番号の表(`uint16` × BindlessResourceCapacity)と
  番号 → Entry* の表を持つ(`TryCreate` で足し、`Release` で末尾と入れ替えて外す。unordered_map の要素は再ハッシュでも動かない)。
- **チャンク並列**: インスタンスの走査順を固定したポインタ配列を作り、64 件以上のチャンクに分けて `TaskGroup` で集める
  (`MeshFeature::CollectDrawPackets` と同じ規則。TaskSystem は `RenderSystem::SetTaskSystem` 経由で EngineLoop が渡す。無い・ワーカー上
  = 逐次)。チャンクは自分の区画(番号ごとの float)だけに書く。
- **ppu の最大を残して mip は 1 回**: 要求ごとに mip を求めず、テクスチャごとに「画面上の UV 1 単位のピクセル数(ppu)」の**最大**だけを残す
  (サブメッシュで 1 回求めた ppu を、テクスチャごとに max するだけ = ハッシュ検索もテクスチャごとの `log2` も無い)。チャンクを max で
  合わせ、テクスチャごとに `MipForPixelsPerUv(最大の ppu)` を 1 回求めて `requestedTop` と最小を取る(view をまたぐ最小は従来どおり)。
- **結果が従来と同じ理由**: `MipForPixelsPerUv` は ppu について単調(ppu が大きいほど細かい mip)なので、ppu の最大の mip = 要求ごとの
  mip の最小。max は順序に依らない = 分け方(チャンク数)に依らず同じ。
  - 単調の根は `log2(float)` の単調性(CRT の実装の性質)。RendererTests `TextureStreamerEstimate.Log2fIsMonotoneOverStreamingRange` が
    mip の境目が来うる範囲(2^-4〜2^26)の全 float(約 2.5 億個)を調べる(違反 0・Debug で約 1 秒)。
    `MipForPixelsPerUvIsMonotoneAroundEveryStep` が境目ごとの ±1024 ulp と全域を調べる。
  - 下限: `MipForPixelsPerUv` は `max(ppu, 1e-3)` で読むので、集める値も同じ式で丸める(同じ値を渡す = 同じ mip)。
  - **NaN**(壊れた変換): 最大に混ぜられないので、番号ごとに「NaN の要求があった」印だけを持ち、合わせた後に `MipForPixelsPerUv(NaN)` と
    最小を取る。NaN の mip は整数への変換に依る(エンジンは **/fp:fast** で、Debug では最も粗い mip になった)= 値を決め打ちしない。
  - **/fp:fast**: 同じ式でもインライン展開先ごとに丸めが変わりうるので、見積もりの式の関数(`MakeViewEstimate` / `EstimateInstance` /
    `SubMeshPixelsPerUv`)と `MipForPixelsPerUv` はインライン展開しない(両経路が同じ機械語を通る)。「従来と同じ」は同じビルドの中の
    逐次の経路(`EstimateMode 0`)との一致で確かめる(`DenseParallelEstimateMatchesSequentialReference`: 24 枚・約 2800 インスタンス・
    1〜3 view の合算・非一様 / 鏡映 / 大きさ 0 / NaN の変換・範囲外のスロット・対象外 / 無効な SRV・TaskSystem あり / なし・
    テクスチャの解放と再作成 = 番号の入れ替え。672 件を比べて全一致、要る mip は 8 種に散らばる)。
- 見送った案(2026-10-13 の描画 CPU の調査): `log2(a/b)` を `log2a − log2b` に分けてテクスチャごとに引き算する形は、floor の境目で値が
  変わりうるので採らない(最大を残す形なら分けずに済む)。`pipeline.Render` と並行に走らせる(非同期)のは、地形・海・川の LOD が
  freeze 中に `MeshFeature` の slot_map を書き換えるのでしない。先読み(`PrefetchView`)は受け入れの順(予算の先着)を変えないよう従来の逐次のまま。
- 実測(2026-10-13・Profile・Venice c01・1920x1080・`r.Streaming.PoolSizeMB 512`・`stats.RenderPhases 100`・`EstimateMode` 1 / 0 を
  ABBA で 4 往復・各 16 区間の中央値・論理 24 コアの機械。ワーカー数はログに出ないので未確認): `StreamAccumulate` **4.70 → 0.60 ms**、Render 位相(待ちを除く CPU)8.98 → 4.94 ms。
  GPU の壁時計は 16.1 ms で変わらない(c01 は GPU 律速になり、減った分は RenderWait へ移る)。残りの 0.60 ms の内訳(ポインタ配列の作成・
  fork-join・合わせ)は未計測。計測中、他のアプリ(デスクトップ・ブラウザ)が GPU を 14〜20 % 使っていた(CPU の区間には影響が小さい)。

## 9. 分析しやすさ(計画・未実装。2026-09-30)

World Partition と ジオメトリストリーミング(`WorldPartition.md`)で、常駐する物が「セルの出入り」と「プールの中身」で
動くようになる。その前に、**どの資産が・誰のせいで・どれだけ** を常に答えられる形にする。W0(計測の準備)に含める。

### 9.1 今あるものと足りないもの

| 今あるもの(§6) | 足りないもの |
|---|---|
| 用途別の内訳(割当量 / ヒープ量 / OS の値を分けて出す) | 資産別・持ち主別の内訳 |
| 上位 N 件: 読み取り専用テクスチャ、バッファと加速構造(本体 / scratch)。D3D12MA の名前を出す | 資産別に統合した一覧、全件の出力。**予約テクスチャは合計に足すだけで個別の一覧に入らない** |
| `debugName`(任意。既定は無し) | 必須の帰属情報。名前の無い確保が作れてしまう |
| ログへの出力 | 保存できる形式、2 時点の差分、ビルド間の比較 |
| 32 MB 以上の確保で予算超過なら警告 | 資産単位の異常の検出 |

### 9.2 台帳: 確保には必ず帰属を付ける

GPU メモリの確保 1 件ごとに次を持つ。**帰属なしの確保は作れない**(生成の API が引数として要求する)。

| 項目 | 中身 |
|---|---|
| 用途 | 既存の分類(§6.1)+ ジオメトリページ、テクスチャタイル、GPU シーン、材質 |
| 資産 | Guid + 世代。資産に由来しない物は「系統名」(例: `RenderGraph/History`、`MeshletScene/Instances`) |
| 確保した場所 | 機能の名前(固定の一覧。自由な文字列にしない) |
| 確保したフレーム / 最後に使ったフレーム | 使った = 常駐要求があった、可視リストに載った、など機能ごとに定義 |

**記録は 2 層**に分ける。区画だけを記録すると、ヒープの空き部分が台帳から抜ける
(例: タイルヒープは要求より大きい単位で作り、その一部だけを割り当てる)。

| 層 | 対象 | 持つもの |
|---|---|---|
| 物理 | **メモリの実体を持つもの(重複しない)**: ヒープ、D3D12MA のブロック、committed 資源。placed 資源は物理に入れない(親ヒープの論理区画として扱う) | 大きさ、常駐優先度、用途 |
| 論理 | 物理の中の区画(タイルの範囲、ページ、配列の範囲、placed 資源) | 親の物理 id、範囲、帰属、状態(使用中 / 空き / 退役待ち) |

照合は**親の物理ごと**に行う: 物理の大きさ = 状態ごとの論理区画の合計(使用中 + 空き + 退役待ち)。
空きと退役待ちも論理区画として記録するので、式の右辺はそれらの和で、別に足し直さない。
**「帰属不明が 0」だけでなくこの等式を検査する**(記録漏れは帰属不明ではなく等式の崩れとして現れる)。

RenderGraph のエイリアス用ヒープは、同じ範囲を時分割で複数の placed 資源が使うので、区画の単純な和がヒープ量を超えうる。
このヒープだけは別の規則にする: **ある時点(フレームの中の 1 点)で生きている区画の範囲の和集合** ≤ ヒープ量、を検査する。
エイリアス用ヒープの論理区画は使用量の集計(資産別・持ち主別)には加えない(§6.1 と同じく、数えるのはヒープ量)。

**帰属を必須にする入口**: 通常の `CreateTexture` / `CreateBuffer` / `CreateHeap` に加え、RHI の内部で直接確保している経路も対象にする。
2026-09-30 時点で確認したもの: トランジェント Upload リングのチャンク、タイムスタンプの読み戻しバッファ、加速構造の本体と scratch
(いずれも `AllocateResource` を直接呼ぶ)。スワップチェーンのように D3D12MA の外にあるものは、物理の層に「外部」として載せる。

「帰属不明」の合計は常に出し、テストでは 0 を要求する。

### 9.3 持ち主: 誰が保持しているか

資産の lease(`WorldPartition.md` §5.6)を持つ側を「持ち主」として記録する。
持ち主 = セル、代理の節、常時常駐の集合、エディタ(プレビュー・サムネイル)、旧世代の保持、システム。

1 つの資産を複数の持ち主が共有する。さらに、lease を返しても**すぐには空かない**
(描画フレームの完了とフェンスを待つ。`WorldPartition.md` §5.6)し、区画を返しても**ヒープは残る**
(同じヒープに他の区画があれば減らない。空になっても一定期間は保持する)。そこで量を分ける。

| 量 | 意味 | 使いどころ |
|---|---|---|
| 単独保持(論理) | その持ち主だけが保持している資産の論理量 | 持ち主ごとの比較 |
| 退役後に再利用できる量 | 単独保持のうち、外した後にプールの中で再利用できる量 | 「このセルを外すと、次に何が入るか」 |
| 返却できるヒープ量 | 外した結果、空になって OS へ返せるヒープの量 | 「このセルを外すと VRAM がいくら減るか」 |
| 共有込み | 保持している全資産の合計。**持ち主の間で足し合わせてはいけない** | 「このセルを単独で読むといくら要るか」 |

「今常駐している量」と「単独でロードしたときに要る量」も区別する。ストリーミングの対象(テクスチャの mip、将来の細部ページ)は、
常駐量が視点で変わるので、lease が保持するのは最低限の常駐分(mip tail、根)だけ。細部は持ち主ではなく
**ストリーマが保持理由を持つ**(§9.5 の「理由の無い常駐」の判定対象から外れる)。

持ち主が 0 なのに生きている資産は、その理由(フェンス待ち、キャッシュ、旧世代の猶予、ストリーマの保持)を必ず持つ。理由の無いものは漏れ。

### 9.4 cook の見積もりと実測を突き合わせる

**cook は 1 つの数ではなく、比べられる形の値を記録する**。実際の確保量は GPU とドライバの配置要件
(`GetResourceAllocationInfo`、予約テクスチャのタイル構成、BLAS の prebuild 情報)で決まり、ストリーミングで時間とともに変わるため。

| cook が記録するもの | 内容 |
|---|---|
| 論理量 | 変換後の形式での中身の大きさ(テクスチャは mip ごと、メッシュは GPU に載せる形へ詰めた後のバッファごと) |
| 全量 | 全 mip・全ページを載せた量 |
| 最低常駐の規則 | 何を常に載せるか(「mip tail」「根ページ」)。**量は記録しない** |
| 計算式の版 | 見積もりの式を変えたら上げる。版の違う記録とは比べない |

最低常駐の**量**は cook では確定できない。テクスチャの mip tail がどの mip から始まるかは、予約テクスチャを作った後に
デバイスへ問い合わせて決まる(タイル構成はデバイス依存)。ランタイムがそれを確定し、cook の mip ごとの論理量から計算する。
メッシュの根ページは cook が決める(形式が cook の出力)ので、こちらは量まで記録してよい。

ランタイムは、そのデバイスの配置要件と**今の常駐状態**(常駐している mip、ページ)を当てはめてから比べる。
次は比較の対象から分ける: ヒープの余白、転送中、旧世代、BLAS の本体と scratch(本体は prebuild の値、scratch は一時的)。

ずれが残ったときの原因は限られる: 見積もりの式が古い、想定外の複製、形式の変換、ストリーマが引き受けなかった。
**大半の異常は cook の時点で検出する**(§9.5 の cook の規則)。突き合わせは、cook で見つからない物を拾うための補助。

### 9.5 異常の検出

規則はデータとして持ち、しきい値はプロジェクト設定。既知の例外の一覧は減らす一方で運用する。

| 段階 | 規則の例 |
|---|---|
| cook(静的) | テクスチャの解像度が、世界のどこから見ても最も細かい mip を要さない(UV 密度と配置から)/ 三角形の密度が大きさに対して過剰 / 同じ内容で Guid が違う(内容ハッシュの一致)/ 非圧縮の形式 / ストリーミング対象外になる大きなテクスチャ / BLAS が描画用メッシュに対して大きすぎる / セルの種類数・材質数が上限超え |
| cook(統計) | 資産の種類ごとに分布を取り、外れ値を挙げる(同種の中央値の何倍か)。絶対値のしきい値だけでは見つからない物を拾う |
| 実行時 | 持ち主 0 で理由の無い資産 / 長く使われていない常駐 / セルの往復で増え続ける量 / 見積もりとのずれ / 旧世代の残り / プールの断片化(下記) |

**使用率と断片化は別に扱う**。使用率 = 割当量 ÷ ヒープ量(ヒープ量 0 は未定義)で、同じプールの中でだけ意味がある
(全体で割ると、エイリアス用の placed を割当量から除いているので分子と分母の対象がずれる)。
プールは拡張直後と回収猶予の間は空きが多いのが正常で、使用率が低くても異常ではない(ヒープがあって割当量 0 なら使用率 0)。

断片化は、最大の連続空き、要求サイズに対する配置の失敗(空きの合計は足りるのに入らなかった)で判定する。
拡張直後・回収猶予中・割当量 0 の状態は判定から外す。

実行時の検出は、経路試験と全セル計測(`WorldPartition.md` §6.3 / §8.1)の中で自動で回す。

### 9.6 記録・差分・比較

- `gpu.memory.snapshot <path>`: 台帳の全件を決まった形式(JSON)で書き出す。上位 N 件に切らない
- `zen vram diff <a> <b>`: 2 つの記録の差を、用途 / 資産 / 持ち主でまとめて出す。増えた物・減った物・新しく現れた物
- `zen vram why <guid>`: その資産を誰が保持しているか、なぜ常駐しているか、cook の見積もりとの差
- 計測の自動化と合わせ、ビルドごとに記録を残して比べる
- 同じ内容を Operations からも引ける

### 9.7 確保と解放を原因つきで追う

確保と解放のたびに「きっかけ」(セルのロード、ストリーミング、世代の切替、解像度の変更、プールの拡張)を記録し、
Tracy のプロットとログへ出す。使用量の山を、その時刻に起きた出来事へ結び付ける。

RenderGraph の一時資源は、パスごとの寿命と、フレーム内の最大値を作ったパスを出す。

### 9.8 見える化

| 表示 | 中身 |
|---|---|
| ビューモード | 画素の下にある資産の GPU 上の大きさを色で出す(ビューモード 39 と同じ経路)。メッシュ / テクスチャ / 合計を切り替え |
| World Partition の地図 | セルを専有量・共有込みの量・見積もりとの差で色分け |
| 一覧(エディタ) | 持ち主 → 資産 → 確保 の階層。資産を選ぶと参照元を表示し、資産を開ける |

### 9.9 順序

1. 台帳と必須の帰属(§9.2)、記録の書き出し(§9.6 の snapshot)。以降の全ての土台
2. cook の見積もりの記録(§9.4)と静的な規則(§9.5)
3. 持ち主(§9.3)。lease の導入(W1 の前提)と同時
4. 差分と `why`、きっかけの記録(§9.6 / §9.7)
5. 見える化(§9.8)

1 と 2 は W0 に含める。プール(G2)を作るときは、最初から区画ごとの帰属を持たせる。
