# RHI: NoGraphicsAPI との対照と取り込み記録

更新: 2026-09-06。対照相手は `E:\NoGraphicsAPI-main`(Sebastian Aaltonen による "No Graphics API" 構想の
Vulkan 1.4 実装。**MIT License, Copyright (c) 2026 Sebastian Aaltonen**)。Zen の RHI(`Engine/Sources/Rhi`)は
同じ構想(bindless 一本・グローバルバリア・ハンドル式・RenderPass/InputLayout 無し)を D3D12 上で採用しているので、
両者を並べて「Zen に無いもの/弱いもの」を洗い出し、良い点を取り込んだ。

## 0. ライセンス表記の方針

NoGraphicsAPI からソースコードは 1 行も複製していない。**設計・API 形状(構造体のフィールド構成、「0 = 残り」の
規約、記述子ヒープへのスロット書き込みモデル、タイムライン駐留コールバック等)を参考にした箇所**には、
その宣言直上のコメントに以下の形で由来を明記する(既存の Godot/O3DE 移植コメントと同じ流儀)。

```
由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の <元の名前>: <何を参考にしたか>。
```

一般的なグラフィックス API 知識(ステンシル状態、D3D12 のフットプリント整列など)に由来する箇所には付けない。
表記のある箇所: `RhiTypes.h` の `TextureFormatInfo` / `TextureCopyRegion` / `TTransientArray` /
`GpuRetireCallback` / `SamplerDesc`。

## 1. 対照表

凡例: ✅同等 / △形は違うが同じ性質 / ❌無い(→ 取り込み or 見送り理由)。

| 領域 | NoGraphicsAPI | Zen RHI(対照前) | 判定 | 今回 |
|---|---|---|---|---|
| リニアデータ | 公開バッファ無し。`GpuRange{gpu,size}` と 64bit ポインタをシェーダが直接追う | `BufferHandle` + `GpuVirtualAddress`(root CBV / IB)、シェーダ読みは bindless raw SRV(`ByteAddressBuffer`) | △ DXIL に 64bit ポインタが無いので GPU 側は VA+index が上限 | CPU 側の型付けだけ取り込み(`TTransientArray<T>` / `AllocateTransientArray<T>`) |
| テクスチャ記述子 | アプリ所有ヒープへ `write_texture_descriptor` | RHI 所有 bindless ヒープ。`GetSrvIndex(handle, TextureViewDesc)` の GetOrCreate | △ 所有者が逆だが index 渡しは同じ | ステンシルプレーンビュー(`TextureViewAspect::Stencil`)を追加 |
| サンプラ | アプリ所有サンプラヒープへ `write_sampler_descriptor`(min/mag/mip・UVW・aniso・compare) | ルート焼き込みの静的サンプラ 8 本のみ。bindless サンプラヒープは確保済みだが**公開 API 無し** | ❌ | `SamplerDesc` / `CreateSampler` / `DestroySampler` / `GetSamplerIndex` を追加 |
| ルートデータ | 各 draw/dispatch に 1 つの CPU 構造体を `vkCmdPushDataEXT` | `SetPushConstants<T>`(b0)+ root CBV(b1..)。スロット構成は RenderCore が注入 | ✅ | 無し |
| バリア | Stage/Access 分離・グローバル `VkMemoryBarrier2` のみ。画像は GENERAL 固定 | `PipelineAccess`(Stage+Access 統合)・グローバル + レイアウト遷移付き `TextureBarrier` + split | ✅ D3D12 はレイアウトを持つので TextureBarrier は必要 | 無し |
| PSO | 頂点レイアウト無し・バインディングレイアウト無し・**ステンシル完全対応**(面別 op / read・write mask / 参照値) | 同方針だが `DepthStencilDesc` は「ステンシルは必要になったら」の TODO、`StencilEnable=FALSE` 固定 | ❌ | `StencilOp` / `StencilFaceDesc` / `DepthStencilDesc` 拡張 / `SetStencilReference` / `stencilAction` / readOnly DSV のステンシル読み取り専用化 |
| フォーマット情報 | `get_texture_format_info()` constexpr 表(ブロック寸法・バイト数・深度/ステンシル) | 無し(D3D12 の `GetCopyableFootprints` に依存。Null は 4bpp 決め打ち) | ❌ | `TextureFormatInfo` / `GetTextureFormatInfo` / `IsStencilFormat` / `ComputeTextureUploadLayout` |
| コピー | `TextureCopyDesc`(mip・スライス範囲・offset・extent・pitch。0 = 残り) | サブリソース全域のみ(`CopyBufferToTexture(tex, mip, slice, buf, off)`) | ❌ | `TextureCopyRegion` + region 版 `CopyBufferToTexture` / `CopyTextureToBuffer` / `CopyTextureRegion` |
| 完了/寿命 | `TimelinePoint` + `DeleteQueue`(タイムライン値 + 128B インプレースコールバック) | `SyncPoint`(キュー別フェンス)+ 内部 `DeferredRelease`(RHI 資源専用のフィールド列挙) | △ RHI 外の後始末を GPU 完了へ揃える口が無い | `GpuRetireCallback`(InplaceFunction 64B)+ `DeferUntilRetired` |
| テクスチャ配置 | `TextureHeap` + アプリ側 `TextureAllocator`(サブアロケータはライブラリ側) | `HeapHandle` + placed `CreateTexture` + OffsetAllocator(RenderGraphPool) | ✅ | 無し |
| 提出 | 一括 `submit(commands, completion)`・one-shot コマンドバッファ | `CommandQueue::Submit(contexts)` → `SyncPoint`・コンテキストはプール再利用 | ✅ | 無し |
| 間接描画 | `GpuRange` 引数 + `stride` 引数 | `BufferHandle+offset` + カウントバッファ。stride はコマンドシグネチャに固定 | △ | 見送り(stride 別シグネチャの需要が出てから) |
| Caps | `DeviceCaps`(push 上限・記述子サイズ・BC/ASTC 可否) | 機能フロア固定(SM6.6/Tier3/EnhancedBarriers/MeshShader)。caps 分岐を作らない方針 | △ 方針差 | 見送り(合意済み方針を維持) |
| ルートの GPU 常駐 | 見送り(push data はCPU起点) | 同じ | ✅ | 無し |

## 2. 取り込んだもの(2026-09-06)

すべて `Engine/Sources/Rhi` と `RhiTests`。D3D12 実装 + Null ミラー + テスト付き。

1. **フォーマット情報表** `GetTextureFormatInfo(TextureFormat)`: ブロック寸法・bytesPerBlock・hasDepth/hasStencil。
   `RowSizeInBytes/NumRows` ヘルパ。`ComputeTextureUploadLayout(format, w, h, depth, slices)` は
   D3D12 の `GetCopyableFootprints` と同じ 256/512 整列規則で、部分領域や Null バックエンドでも同じ数値を出す。
   `TextureUploadLayout` に `depthPitchInBytes / slicePitchInBytes / numSlices` を追加(既存フィールドは不変)。
2. **部分領域コピー** `TextureCopyRegion{mip, firstSlice, sliceCount, x,y,z, width,height,depth}`(0 = 残り)と
   `CommandContext::CopyBufferToTexture(dst, region, src, off)` / `CopyTextureToBuffer(dst, off, src, region)` /
   `CopyTextureRegion(dst, dstRegion, src, srcRegion)`。複数スライスは `slicePitch` 間隔で 1 バッファに並べる。
   `Device::GetTextureUploadLayout(handle, region)` がバッファ側レイアウトを返す。
   バッファオフセットは 512 整列(`TexturePlacementAlignment`)、BC のオフセットはブロック境界(アサート)。
   既存のサブリソース全域版はそのまま(51 箇所の呼び出しは無改造)。
3. **ステンシル**: `StencilOp` / `StencilFaceDesc` / `DepthStencilDesc::{stencilTestEnable, stencilRead/WriteMask, frontFace, backFace}`、
   `CommandContext::SetStencilReference(uint8)`(参照値は PSO に焼かず動的)、
   `RenderingInfo::DepthStencilAttachment::stencilAction`(深度と独立の load/store・クリア)、
   `TextureViewAspect::Stencil` の SRV(D3D12: `X32_TYPELESS_G8X24_UINT` + PlaneSlice 1)。
   readOnly DSV は `READ_ONLY_DEPTH | READ_ONLY_STENCIL`(ステンシル有りフォーマット)= `DEPTH_STENCIL_READ` レイアウトと整合。
   ステンシルテストを有効にした PSO の depthFormat がステンシル無しなら生成時アサート。
4. **動的サンプラ** `SamplerDesc`(min/mag/mip・UVW・maxAnisotropy・compare・border・LOD)→ `CreateSampler` →
   `SamplerHandle` → `GetSamplerIndex` → シェーダ `SamplerDescriptorHeap[index]`(Slang は `DescriptorHandle<SamplerState>`)。
   容量 `BindlessSamplerCapacity`(256)超過は無効ハンドル。破棄は遅延解放。静的サンプラは従来どおり既定の高速路。
5. **GPU 完了駐留コールバック** `Device::DeferUntilRetired(GpuRetireCallback)`: 登録時点の全キュー提出済みフェンスを
   越えたら `BeginFrame` か `WaitIdle` で呼ぶ。RHI 外の資源(サブアロケータのブロック、外部 SDK オブジェクト等)の回収用。
   Null は即時呼び出し。
6. **型付きトランジェント** `TTransientArray<T>` / `AllocateTransientArray<T>(device, count, alignment=16)`。

## 2.5 描画側への接続(2026-09-06 同日追記)

RHI に入れた部分コピーと動的サンプラを、実際に使う層へ結線した。

- **RenderGraph 部分領域コピー** `ZnRenderCore/RenderGraph/RenderGraphCopy.h`:
  `AddCopyTextureRegionPass` / `AddCopyBufferToTextureRegionPass` / `AddCopyTextureToBufferRegionPass`。
  `TextureCopyRegion` → 追跡範囲(`ToSubresourceRange`)を組み、転送先は領域が mip 全域なら `Write`(全上書き=旧生産者 cull 可)、
  部分なら `ReadWrite`(旧内容依存=生産者保持)で宣言する。転送先バッファへの部分書き込みも `ReadWrite`。
  併せて `RenderGraph::MaterializeViews` は ShaderResource usage の無いテクスチャの SRV ビュー(コピー追跡専用)を
  実体化しないようにした(従来は CopyDst 追跡に SRV ビューを使うテクスチャに ShaderResource usage が要った)。
- **GpuUploadManager::UploadTextureRegion**(密な行 → 256/512 整列ステージング → region 版 CopyBufferToTexture)。
  部分更新は既存内容を残すため遷移元 `currentAccess` を受け取り、同一テクスチャで全域(Undefined)と部分が混在したら
  Undefined を優先しない。用途 = 地形/仮想テクスチャのタイル更新、アトラス。
- **マテリアルのサンプラ → CreateSampler**: `SamplerCache`(RenderCore。記述ごとに 1 スロット共有、**index 0 = LinearWrap 固定**)を
  RenderSystem が所有し、`MaterialBindingCache` が bind 時にアドレスモード(override / テクスチャ既定)+ `r.Material.MaxAnisotropy`
  (既定 1 = 従来どおりトライリニア)から記述を作って index を得る。パラメータブロックのテクスチャ参照は
  **下位 24bit = SRV / 上位 8bit = サンプラ**(`ZnRenderer/MaterialTextureRef.h`)に変更し、`ZenMaterial.slang` の
  `sampleBindless2D` 群は静的サンプラ switch から `SamplerDescriptorHeap[index >> 24]` へ。`PathTracer.slang` のマスクも 0x00FFFFFF に更新。
  **旧規約(上位 2bit = アドレスモード)で焼かれた cooked グラフマテリアルは再 cook が必要**(旧 DXIL は下位 30bit を
  SRV として読むためサンプラ bit が index に混入する)。Engine 側シェーダ(17 本)は ShaderAssets で再ビルド済み。
  テスト: `RenderCoreTests`(RenderGraphCopyTest 3 本 = 実 GPU 往復、SamplerCacheTest 2 本)全 47 本通過。

## 2.6 洗練(2026-09-06 同日・重複除去と単一の真実化)

- **コピー経路 1 本化**: `CopyBufferToTexture(tex, mip, slice, …)` / `CopyTextureToBuffer(…, mip, slice)` の全域版は
  region 版(`{mip, slice, sliceCount=1}`)への委譲になり、D3D12 のフットプリント組み立てはフォーマット表由来の
  1 経路のみ。`Device::GetTextureUploadLayout(mip)` も `ComputeTextureUploadLayout` へ寄せ、Debug 構成だけ
  `GetCopyableFootprints` と突き合わせるアサートで表の食い違いを捕まえる。
- **GpuUploadManager**: `UploadTexture` は「mip × 1 スライス全域・遷移元 Undefined」の `UploadTextureRegion`。
  `PendingTextureCopy` は region 1 本(isRegion/mipLevel/arraySlice を削除)。
- **mip 寸法の唯一の計算箇所** `rhi::GetTextureMipExtent(desc, mip)`(width/height/depth/arraySize)。
  `ResolveTextureCopyRegion` / D3D12 の領域検証 / RenderGraph の全上書き判定が共用。`rhi::CoversWholeMip` も追加。
  `IsDepthFormat` はフォーマット表 `hasDepth` の別名になった(表が唯一の真実)。
- **サンプラ設定の即時反映**: `r.Material.MaxAnisotropy` の変更は世代カウンタを進め、各 `MaterialBindingCache` が
  `RenderSceneBinder::BeginFrame` で世代差を見て全結線を破棄 → 破棄した材質を `Reloaded` 変更として使用 entity を
  再同期する(ホットリロードと同じ経路。アセット再ロードは無く、PSO は SourceHash キャッシュで共有されるので再結線は安価)。
  複数シーンにそれぞれ結線キャッシュがあるため、通知ではなく世代比較で伝える。

## 2.7 精査 2 回目(2026-09-06・遅延削除キューとその周辺)

NoGraphicsAPI 本体の内部 `DeleteQueue` / 公開 `DeleteQueue` / コマンドコンテキストのリタイア管理 / `acquire` の
空フレーム契約を読み直して取り込んだもの。

- **回収キューをバックエンド非依存の器へ** `ZnRhi/RetireQueue.h`: `RetireFences`(キュー別フェンスの組)、
  `TRetireRing<T>`(vector 格納・倍成長・順序保持・単調増加アサート)、`TRetireQueue<T>`(先頭から完了済みだけ Drain)、
  `RetireCallbackQueue`(`DeferUntilRetired` 用・全バックエンド共通)。D3D12 が差し込むのは項目型 `DeferredItem`
  (Object/BindlessIndex/SamplerIndex/Rtv/Dsv の 1 件 1 固定サイズ)、完了判定、リタイア値の捕まえ方の 3 点だけ。
  Null も同じ `RetireCallbackQueue` を使い、BeginFrame/WaitIdle で流す(D3D12 と同じ「登録直後には呼ばれない」契約)。
  由来コメントは RetireQueue.h の先頭に集約。
- **リタイア値の穴を塞ぐ**: 以前は Destroy 時点の「提出済み最終フェンス」で判定していたため、開いている(未提出の)
  コンテキストが参照している資源を次の BeginFrame で解放し得た。NoGraphicsAPI 式に、そのキューに開いているコンテキスト
  があれば**次の Signal 値**をリタイア値にする(`CaptureRetireFences`)。開いている数は AcquireContext/ReturnContext で数える。
  回帰テスト `DeferUntilRetiredWaitsForOpenContextSubmission`。
- **per-Destroy のヒープ確保をゼロに**: 旧 `DeferredRelease`(vector 4 本入り構造体の deque)を撤去。テクスチャ 1 枚の破棄は
  「リソース 1 件 + ビューの件数」の固定サイズ項目になり、リングの成長時以外に確保は起きない。テスト `RetireRingGrowsAndDrainsInOrder`。
- **提出漏れの検出**: `EndFrame` で「未提出のコンテキストが 0 本」をアサート(NoGraphicsAPI の「begin したバッファは次の
  submit で必ず消費」と同じ契約)。
- **トランジェント確保をコピー元に**: `TransientAllocation::buffer`(チャンクのバッファハンドル)を追加。チャンク生成時に
  バッファプールへ登録(`RegisterTransientChunk`、所有はアロケータ側で DestroyBuffer 不可)。512 整列で確保すれば
  `CopyBufferToTexture(tex, region, alloc.buffer, alloc.offsetInBytes)` でステージング無しに部分更新できる
  (NoGraphicsAPI の「コピーは任意アドレス範囲を受ける」の D3D12 版)。テスト `CopyBufferToTextureRegionFromTransient`。
- **0 寸法のスワップチェーン**: `Resize(0, h)` / `Resize(w, 0)` はバックバッファを解放して**描画不可**状態にし、`ResizeBuffers` を
  呼ばない。`IsDrawable()` を追加、`Present` は no-op、`GetCurrentBackBuffer` は無効ハンドル。UiRenderer は描画不可の窓を
  スキップする(NoGraphicsAPI の `acquire` が描画可能寸法の無いとき空フレームを返す契約と同形)。Null にも `IsDrawable`。

見送り(前回の精査どおり): Vulkan の timeline 値差クランプ、記述子スロット再利用のアプリ責任化、生成直後レイアウト遷移の自動積み。

検証: RhiTests 59 本(RetireQueueTest 4 本 = 純 CPU、Device/Copy の追加 3 本含む)・RenderCoreTests 47 本・RenderIntegrationTests 8 本通過。

## 3. 見送ったもの(理由)

- **シェーダ側 64bit ポインタ**: DXIL/SM6.6 に無い。Slang のポインタは SPIR-V 限定。GPU 側は VA + bindless index を維持。
- **Stage/Access 分離**: `PipelineAccess` 統合フラグは RenderGraph のバリア導出と `TextureLayoutClass` 写像に密結合しており、
  分離しても表現力は増えない(D3D12 Enhanced Barriers も SYNC/ACCESS を対で受ける)。
- **DeviceCaps 公開**: 機能フロア固定・caps 分岐禁止の合意(2026-06)を維持。`SupportsRayTracing/SupportsInt64Atomics` の
  2 つが例外的な実機差の吸収点で、それ以上は増やさない。
- **間接描画の stride 引数**: D3D12 のコマンドシグネチャは stride 固定。必要になった時点で stride 別シグネチャのキャッシュを作る。
- **ステンシル参照値の PSO 焼き込み**: D3D12/Vulkan とも動的設定が標準。PSO 順列を増やさない方向を採る。
- **アプリ所有の記述子ヒープ**: Zen は RHI が bindless ヒープを所有し index を貸し出す(ビューの GetOrCreate と遅延解放の
  一元化のため)。所有者を移す利点は D3D12 では小さい。

## 4. 検証

`Zen-RhiTests.exe`(Profile)51 本全通過(2026-09-06)。追加テスト:
`FormatInfoTest.cpp`(表の網羅・整列計算・region 解決)、`TextureCopyRegionTest.cpp`(部分アップロード/部分リードバック/
テクスチャ間領域/配列スライス一括)、`StencilTest.cpp`(ステンシルマスク描画 + 読み取り専用 DSV + ステンシル SRV)、
`SampleTest.cpp::DynamicSamplerAddressModes`(Clamp/Wrap の差で index の実効を確認)、
`DeviceTest.cpp::DeferUntilRetiredRunsAfterGpuCompletion / AllocateTransientArrayTyped`。
Null バックエンドは公開サーフェスをミラーしたが、ビルドは Linux クロス(opt-in)のみなので未検証。
