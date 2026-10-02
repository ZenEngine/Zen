# RHI の golden 照合テスト

`Zen-RhiTests.exe` の `Golden*` テスト(138 本、2026-10-02 時点。うち 4 本は §5-1 の SM 6.8 検証)。RHI の各機能で決まった場面を描き(または計算し)、
結果を正解データ(golden)とバイト・画素単位で照合する。

- 参考元: agfx(MIT License, Copyright 2026 Amélie Heinrich)の `src/agfx/agfx_tests/tests` と `data/tests/golden`。
  golden は agfx からのコピー。テストの場面はテストの記述と golden の画素から組み直したもの(agfx のシェーダ本体は参照していない)。
- 帰属: 参考にした範囲はソース中で `// @thirdparty Begin - agfx` 〜 `End` で囲み、各フォルダに `agfx.tps`、
  ライセンス全文は `Engine/Sources/RhiTests/Golden/LICENSE`。agfx 由来のものはテスト(`Engine/Sources/RhiTests/`)だけにあり、
  ランタイムには入れない。

## 1. 置き場所

| 場所 | 中身 |
|---|---|
| `Engine/Sources/RhiTests/Golden/` | golden(`.png` = RGBA8 画像 / `.hdr` = Radiance RGBE の浮動小数画像 / `.bin` = 生バイト列)、`LICENSE`、`agfx.tps` |
| `Engine/Sources/RhiTests/Private/Golden.h/.cpp` | 照合: `MatchesGolden` / `MatchesGoldenHdr` / `MatchesGoldenBytes` / `LoadGoldenBytes` |
| `Engine/Sources/RhiTests/Private/GoldenTestCommon.h` | fixture `GoldenRhiTest`(任意寸法のターゲット、深度ターゲット、`RegionIs`、`GoldenCaseName`) |
| `Engine/Sources/RhiTests/Private/Golden*Test.cpp` | 系統ごとのテスト |
| `Engine/Sources/RhiTests/Shaders/*.slang` | テスト用シェーダ。`CompileShaders.ps1` の `Header = 'GoldenShaders.h'` のエントリが `Generated/GoldenShaders.h` に埋め込まれる |

## 2. 照合の約束

- golden が無い・読めない・寸法が違う → **失敗**(SKIP しない)。
- `.png`: チャンネルごとの許容差 `channelTolerance`(既定 1)を超えた画素の数が `maxMismatchedPixels`(既定 0)以下なら一致。
  許容 1 は、UNORM8 への変換で理論値がちょうど x.5 になる画素(丸めの向きが GPU 依存)を吸収するため。
- `.hdr`: RGBE は 3 成分で指数を共有するので、画素の最大成分に対する相対誤差(既定 1/64)で比べる。アルファは比べない。
- `.bin`: 完全一致。
- 不一致のときは実際の結果と差分画像を `Engine/Saved/RhiTests/GoldenFailures/` へ書く(差分画像: 赤 = 許容超え、暗い黄 = 許容内の差)。
- golden 照合の前に、式で作った期待値(画素数・厳密値・count/args の読み戻しなど)も確かめる。golden を差し替えても壊れた出力が
  正解にならないようにするため。
- **許容差・不一致数を緩めて通すのは禁止**(必要なら理由と差分画像を添えてユーザーに確認)。golden の更新も同様。

## 3. 系統と本数

| 系統(fixture) | 本数 | 内容 |
|---|---|---|
| 深度 `GoldenDepthTest` / `GoldenDepthCompareTest` | 13 | 深度書き込み on/off、比較関数 8 種、クリア値、深度クランプ(`depthClipEnable = false`) |
| ブレンド `GoldenBlendCaseTest` | 16 | 係数 10 種、演算 5 種、アルファブレンド |
| MRT `GoldenRhiTest.Mrt` | 1 | 2 枚へ別々のランプ → コンピュートで合算 |
| ラスタ `GoldenRasterTest` / `GoldenRasterStateTest` | 17 | 三角形、カリング、巻き順、ワイヤーフレーム、線、点、discard、push 定数、インデックス(16/32bit)、シザー、ビューポート、インスタンス/開始位置 |
| 間接 `GoldenIndirectTest` | 9 | Draw / DrawIndexed / DispatchMesh(mesh・task+mesh)/ Dispatch の間接実行(GPU が引数を書く、count バッファで打ち切り) |
| メッシュ `GoldenMeshTest` | 2 | mesh / task + mesh の直接起動 |
| PSO の種類 `GoldenPipelineColorTest` / `GoldenPipelineDepthOnlyTest` | 6 | VS+PS / MS+PS / AS+MS+PS、PS 無しの深度のみ PSO(VS / MS / AS+MS) |
| コンピュート `GoldenComputeTest` | 13 | アトミック、複数ディスパッチ(バッファ/テクスチャ)、共有メモリ、2D / 2D 配列 / 3D の書き込みと読み込み、Compute → Graphics キュー受け渡し、UAV バリア、HDR 書き込み |
| バッファビュー `GoldenBufferViewTest` | 2 | ByteAddress、ルート CBV |
| コピー `GoldenCopyTest` | 11 | バッファ⇄バッファ / テクスチャ(mip・スライス)、テクスチャ間 |
| レンダーパス `GoldenRenderPassTest` / `GoldenRenderPassSubresourceTest` | 9 | Clear / Load / DontLoad、面・mip・スライスへのクリアと描画 |
| エイリアシング `GoldenAliasingTest` | 2 | 同じヒープ位置の placed テクスチャを discard バリアで時分割、ハザードの順序 |
| サンプリング `GoldenSampleTest` / `GoldenSamplerStateTest` / `GoldenSamplerComparisonTest` | 22 | 2D / 2D 配列 / 3D / キューブ / 深度、フィルタ、アドレスモード、比較サンプラ、Gather、ハンドル・ビューの同一性、sRGB ビュー |
| レイトレース `GoldenRayTracingTest` | 15 | RayQuery: 三角形、複数プリミティブ、バリセントリック・プリミティブ ID・インスタンス ID、非不透明候補、インスタンスによる不透明の上書き(ForceOpaque / ForceNonOpaque)、インスタンス、BLAS 共有、refit(`UpdateBlas`)、頂点更新後の再ビルド、コンパクション |

RT 非対応 GPU では `GoldenRayTracingTest` は既存 `RayTracingTest` と同じ理由付きの SKIP。

ほかに `DeviceTest.cpp` の `RhiTest.AdapterInfoReportsNameAndDriverVersion`(GPU 名・ID・ドライバ版数・VRAM。agfx の device_info_driver_version を移植)も同じ参考元を持つ。

## 4. 参考元から形を変えたもの

| テスト | 変えた点 |
|---|---|
| 間接の複数コマンド・mesh 間接 | Zen の間接シグネチャは drawID(コマンドごとのルート定数)を注入しないので、列番号を引数に埋める(Draw = 頂点数 6(列+1)、DrawIndexed = 開始インデックス、DispatchMesh = グループ数)。**drawID 自体は検証していない**。D3D の `SV_VertexID` は `StartVertexLocation` を含まないので、Draw では開始位置を使わない |
| PSO の種類 | PSO キャッシュ API が無いので、キャッシュ往復の代わりに同じ desc で作り直した PSO で描き足す |
| `ConstantRootCbv` | CBV ディスクリプタが無いのでルート CBV(b1)で渡す |
| `UavBarriers`、複数ディスパッチ | バッファは RAW、バリアはグローバルの 1 種(バッファ用/テクスチャ用の区別は検査できない) |
| `copy_texture_to_buffer` | バッファ側オフセット 256 は Zen の 512 整列の契約に反するので、一時バッファ + CopyBuffer で同じバイト列を作る |
| `RebuildBlasAfterVertexUpdate` | 更新を許さない BLAS を頂点の書き換え後に作り直す経路(refit は `UpdateBlasRefitsVertices` が元のテストと同じ手順で確かめる) |
| キューブ面 | 6 層の 2D 配列の層として扱う。配列への Texture2D ビューは Zen が禁止なので単スライスの Texture2DArray ビュー |

## 5. 移植していないもの(RHI に機能が無い)

RHI への機能追加はユーザー判断待ち。足すなら Zen の設計として実装する(agfx のコードは持ち込まない)。

| 参考元のテスト | 足りないもの |
|---|---|
| copy_queue_to_render_queue / queue_chain_copy_compute_render | コピーキューでテクスチャを扱う COMMON レイアウト(`PipelineAccess` に相当値が無い) |
| AliasBufferOverlap | ヒープへのバッファ配置(`CreateBuffer(desc, heap, offset)`) |
| rt_trace_aabb_* / rt_mixed_geometry_* | プロシージャル AABB の BLAS |
| スクラッチ再利用・オフセット、AS のクローン(非圧縮のコピー)、TLAS アドレス | 外部スクラッチ、AS のクローン、AS の GPU アドレスの API |
| buffer_view_structured / buffer_view_handle | structured / constant のバッファビュー(RAW 一本化の方針) |
| pipeline_cache のキャッシュ往復、pipeline_cache_compute | PSO キャッシュ API(compute 版は既存テストと重複) |

## 5-1. 間接コマンドの識別: startInstance 案(SM 6.8)の検証

Zen の間接シグネチャはコマンドごとの定数(drawID)を持たない。代わりに「startInstance = コマンド識別子」とし、
シェーダは SM 6.8 の `SV_StartInstanceLocation` で読む案を `GoldenStartInstanceTest` / `GoldenRhiTest.DeviceSupportsShaderModel68` で検証した
(2026-10-02、RTX 3070 / ドライバ 32.0.15.7602 の機で全通過)。

- 直接 Draw の firstInstance、GPU が書いた間接 Draw / DrawIndexed(3 コマンド・count バッファ)の startInstance がどちらも届き、
  `draw_indirect_multi.png` / `draw_indexed_indirect_multi.png` と一致する。`SV_InstanceID` は 0 から数える(startInstance を含まない)。
- producer が startInstance を 0 に書くよう壊すと、args の検査と golden の両方で落ちる(検出力の確認)。
- 必要なもの: VS を sm_6_8 でコンパイルできる DXC(1.8 以降。`CompileShaders.ps1` はリポジトリの `Engine/binaries/tools` の DXC 1.9 を使う)。
  機能フロアは SM 6.6 のままなので、**SM 6.8 非対応の機ではこの 4 本は失敗する**(フロアを上げるかはユーザー判断待ち)。
- メッシュシェーダの間接実行(DISPATCH_MESH)には startInstance に当たる値が無く、この案では識別できない。

## 6. シェーダを足す・変えるとき

1. `Shaders/<Name>.slang` を書き、`CompileShaders.ps1` の `$entries` に `Header = 'GoldenShaders.h'` で登録。
2. `powershell -File Engine/Sources/RhiTests/Shaders/CompileShaders.ps1` で `Generated/` を再生成(手動)。
3. `.cpp` / `.slang` を新規追加したら Sharpmake の再生成(`Verify.ps1` は既定で行う)。
