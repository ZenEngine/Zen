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
| RenderGraph ヒープの回収 | `RenderGraphResourcePool`: 割り当ての無いフレームが `FramesUntilHeapRelease`(64)続いたヒープを破棄。空いた index は次の新規ヒープが再利用する |
| 大きい確保の警告 | 32 MB 以上の確保で予算を超えるなら `LogRhiMemory` Warning に名前とサイズを出す(溢れさせた犯人の特定用) |
| 内部解像度の自動制限 | `VideoMemoryRenderScaleLimit`(RenderSystem 所有・BeginRenderFrame で更新)。超過中は 120 フレームごとに上限を 0.85 倍(下限 `r.RenderScale.VramLimitMin` = 0.5)、空き 10% 以上で 1 段戻す。戻した直後の再超過で戻す待ちを倍にする。ViewportRenderer が `r.RenderScale` をこの上限でクランプ。`r.RenderScale.VramLimit 0` で無効。アップスケーラが自前の比を返す構成ではそちらが優先 |

下げる間隔(120)をヒープ回収(64)より長く取るのは、前の段で使われなくなったヒープが破棄されて使用量に
現れてから次を判断するため。

## 3. 採らないもの

- **Residency Manager**(コマンドリストごとの常駐セット): bindless では届きうるヒープを全部登録するしかなく、
  追い出しで CPU が止まる。Snowdrop もエディタ限定。Zen は bindless 一本なので導入しない。

## 4. 次(未着手)

- テクスチャストリーミング。作るなら最初からタイルリソース(reserved resource)で:
  ヒープは同じ解像度の mip だけを入れる 64 MB 単位、回収は最高解像度のヒープから 1 mip ずつ、
  64 KB 未満の小 mip は通常テクスチャのまま、タイルのマップ更新はコピーキューでクリティカルパス外。
  予算の真実は OS 側(テクスチャ予算・品質設定を別に持たない)。受け手が増えたら `VideoMemoryStatus` を共通の入力にする。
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
- 予算の見える化を失わない(テクスチャ予算を別に持たない代わりに、ストリーマが今どれだけ使っているかは常に出す)。
