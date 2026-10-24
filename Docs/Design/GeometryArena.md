# GeometryArena — メッシュの形状データを共有バッファ + オフセットで持つ

状態: **設計(2026-10-07)。未実装。** Codex の設計レビュー後、ユーザーの承認を得てから着手する。
起点: `MeshStreaming.md` §13 の「ジオメトリの SRV をプール全体 1 本 + インスタンスの先頭オフセットにする」。

## 1. 目的

- メッシュの頂点・メッシュレット・インデックスを、メッシュごとのバッファではなく**少数の大きなバッファ(アリーナ)**に置き、
  シェーダは「アリーナの SRV(一様)+ インスタンスが持つ byte オフセット」で読む。
- 得るもの:
  1. **参照先の SRV の数と種類が減る**。`nonuniform` が**完全に消えるのはアリーナが 1 本の構成だけ**(固定 SRV = 一様)。
     複数アリーナでは、アリーナの選択は wave 内で一様と保証できないので `nonuniform` は残る(選ぶ先が数本に減るので、
     ディスクリプタのスカラー化のループが 1 回で済むことが多い = AMD / Intel で軽くなる見込み。未計測)。
     付け忘れ(GBV 1451)の対象も「アリーナを選ぶ 1 か所」に集まる。
  2. メッシュストリーミングの「メッシュごとの範囲 SRV」(MeshStreamer.cpp:216-230)が要らなくなる = SRV の生成・遅延解放が消える。
  3. メッシュ追加・削除で SRV が増減しない(bindless ヒープの消費がメッシュ数に比例しない)。
- 得ないもの: マテリアルのテクスチャの `nonuniform`(画素ごとに別マテリアル = 本質的)。GPU 時間の改善は NVIDIA では小さい見込み(未計測)。

## 2. 現状(2026-10-07 の調査。行は当日)

| 種類 | 持ち方 | 読み手 |
|---|---|---|
| 非ページの静的メッシュ | `StaticMeshRenderResource` がメッシュごとに 3 本: 頂点(32B ヘッダ + 16B/頂点 + 植生 8B + 属性 8B)/ インデックス(`Index|ShaderResource`)/ メッシュレット(ヘッダ・LOD 表・頂点 index・三角形・cullInfo・ストリーミングヘッダを連結)。SRV は作成時の全域 raw ビュー(`GetSrvIndex`) | メッシュレット系(Cull / Raster / SwRaster / ShadowRaster / Velocity / Resolve / DebugView)、レガシー描画(Material.slang・ShadowDepth 等が `gVertexBufferIndex` + `gVertexOffsetBytes`)、RT(RtShadeEntry)、エフェクトのメッシュ粒子 |
| ページ化メッシュ | `MeshStreamer` のプール 1 本(根の領域 = OffsetAllocator 16B 粒度 + 64KB ページ)。メッシュごとに**範囲 SRV**(根の先頭〜プール末尾)を 2 本 | 同上(インデックスは代用形状用の別バッファ) |
| スキン | インスタンスごとの出力 2 本(ping-pong。`UnorderedAccess`) | `skinnedVertexSrv` / `prevVertexBufferSrv` |
| 頂点の差し替え | 地形・海の GPU 生成バッファ(ノード / カスケードごと) | `vertexBufferOverrideSrv` |
| GPU 生成のインスタンス | 植生の散布・インポスタ(`GpuInstanceRangeTemplate` の SRV を GPU がレコードへ書く) | FoliageScatterGen.slang |

**制約(設計の前提)**
- `MeshVertex.slang` は**束ねた SRV の先頭 0 にヘッダがある**前提で読む(`Load3(0)` / `Load(12)` / `Load2(20)`、頂点 = `32 + offset`)。
  これがメッシュごとの SRV(とページ化の範囲 SRV)が要る理由。
- raw SRV は 2^27 要素 × 4B = **512MB** まで、先頭は 16B 境界(D3D12)。`CreateBufferRangeSrv` が検査している。全域 SRV の `CreateBuffer` 側には検査が無い(未確認・要確認)。
- `MeshletInstanceRecord`(128B)に空きバイトは無い・`flags` に空きビットも無い。レコードの byte 96 の SRV 欄には
  **5 つの書き手**がいる: 静的メッシュ・ページ化メッシュ(範囲 SRV)・スキン・頂点の差し替え(地形 / 海)・GPU 生成の植生
  (`FoliageScatterGen.slang` が GPU 上で直接書く)。意味を変えるなら全員を同時に移すか、旧形式と区別できる表し方が要る。cook 済みマテリアルのリゾルブ DXIL が
  `ZnShaders/**` を焼き込むが、MaterialCooker の CacheStamp は `ZnShaders/**/*.slang` の内容ハッシュを含む = **シェーダを変えれば自動で再 cook**
  (MeshletGpuScene.slang:7 の「CacheStamp を上げること」は古い記述。この作業で直す)。
- BLAS は GPU VA で頂点・インデックスを参照する(`GetGpuAddress(buffer, offset)`)= 共有バッファの中でも問題ない。
  BLAS のキャッシュは**メッシュ(`&mesh`)で引き**(RenderMeshSystem.cpp:248)、取ったエントリを (バッファ, Serial) で失効判定する
  (RayTracingScene.cpp:187)。ページ化メッシュは既に同じプールを共有し、Serial で区別している。
- 512MB: D3D12 のバッファビューの要素数上限(`D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP` = 27)× raw の 4B。Zen は
  `CreateBufferRangeSrv` と MeshStreamer で検査している(全域 SRV の `CreateBuffer` 側は検査していない = アリーナの作成で検査を足す)。

## 3. 設計

### 3.1 アリーナ
- `GeometryArena` = 1 本の GPU バッファ(`GpuOnly`、`ShaderResource | Index | CopyDst`)+ 範囲を貸す `OffsetAllocator`(16B 粒度。MeshStreamer と同じ)。
  SRV はアリーナ全体の raw ビュー 1 本(**512MB 以下**に作る)。
- アリーナは**伸ばさない**(作り直すと全インスタンスのオフセット・BLAS が無効になる)。足りなくなったら**新しいアリーナを足す**(最大 7 本 = 種類 0..6。種類 7 は §3.2 の逃げ道と「無し」に使う)。
- 種類は 2 つ:
  - **静的アリーナ**: cook 済みメッシュの頂点・メッシュレット・インデックス(非ページも、ページ化の根とページも)。CPU からのアップロードだけ。
  - **動的アリーナ**: GPU が書く頂点(スキンの出力、地形・海の差し替え)。`UnorderedAccess` 付き。フレームをまたいで寿命のある範囲を貸す。
- アリーナの SRV の表は `PerView`(または描画単位の定数)に載せる: `uint arenaSrv[8]`。

### 3.2 アドレスの表し方
- 「どのアリーナの、どこから」= **32bit の GeometryAddress**: 上位 3bit = 種類、下位 29bit = 値。
  - 種類 0..6 = **アリーナ番号**、値 = アリーナ内の 16B 単位のオフセット(1 アリーナ 512MB = 2^25 単位。余りは 0 でなければ不正)。
  - 種類 7 = **SRV の直接参照(移行用の逃げ道)**、値 = bindless の SRV 番号、基点 0。まだアリーナへ移していない書き手
    (スキン・地形 / 海の差し替え・GPU 生成の植生)はこれを書く = 段階の途中でも全員が同じ欄を正しく書ける(§4)。
  - **無し = `0xFFFFFFFF`**(種類 7 + 値 2^29−1)。今の「前フレームの頂点 SRV 0 = 無し」(MeshletScene.cpp:86-88)はこれに置き換える
    (アリーナ 0・オフセット 0 は有効なアドレスなので、0 を「無し」に使えない)。
- メッシュは 2 つ(または 3 つ)の基点を持つ: `vertexBase`(頂点ストリームの先頭 = 32B ヘッダの位置)、`meshletBase`(メッシュレットの先頭)、
  `indexBase`(RT のヒットで使うインデックスの先頭)。メッシュ内の既存オフセット(LOD 表・三角形など)は**基点からの相対**のまま変えない。
- インスタンスレコード(128B)は `vertexBufferSrv` / `meshletBufferSrv`(各 4B)を `vertexBase` / `meshletBase`(GeometryAddress)に**置き換える**
  = 大きさ・配置は変わらない。RtShadeEntry も同様(`vertexBufferSrv` / `indexBufferSrv` → 基点)。

### 3.3 シェーダ: 「バッファ + 基点」を 1 つの型で運ぶ
- 共通の参照型 `GeometryRef { ByteAddressBuffer buffer; uint baseBytes; }` を `ZnShaders.Scene` に置き、**形状を読む関数はすべて
  これを受ける**(バッファだけを受ける読み手を残さない)。`GeometryAddress` から `GeometryRef` を作る関数は 1 か所
  (種類 7 は `nonuniform(SRV)` + 基点 0、アリーナは `nonuniform(gGeometryArenas[n])` + オフセット。単一アリーナ構成では固定 SRV)。
- 移す読み手(2026-10-07 の調査。漏れがあれば G0 で見つかる = 下の検査):
  - 頂点: `MeshVertex.slang`(ヘッダ `+0/+12`、追加属性ヘッダ `+20`、頂点 `+32`)。
  - メッシュレット: `MeshletGpuScene.slang` のローダ(ヘッダ・LOD 表・頂点 index・三角形・cullInfo・ストリーミングヘッダ)。
  - 植生: `FoliageWind.slang`(ヘッダ `+16` / `+28` の直読み、植生ストリーム)。
  - 前フレームの頂点(`MeshletVelocity.slang`)、RT(`RayTracing.slang` の頂点・インデックス)、レガシーの頂点引き
    (`Material.slang` / `WaterMaterial.slang` / ShadowDepth / ShadowDistance / MeshVelocity / MeshPicking / SelectionOutline / Wireframe の
    `gVertexBufferIndex` + `gVertexOffsetBytes`)、エフェクトのメッシュ粒子(`EffectSprite.slang` の `gMeshVertexBuffer`)。
- `MeshletInstanceRecord::MeshletData()` / `Vertices()` は `GeometryRef` を返すように変える(呼び手は `.buffer` 直読みをやめる)。

### 3.4 ストリーミング
- ページ化メッシュのプールは「静的アリーナの 1 本」として扱う(根の領域 + ページの区画は今のまま)。範囲 SRV は作らない。
- 非ページのメッシュも同じ静的アリーナへ置く = メッシュの種類で読み方が分かれない。

### 3.5 寿命と断片化
- メッシュの解放で範囲を返す。GPU がまだ読んでいる範囲は既存の遅延破棄(フレーム数)と同じ規則で返す。
- 断片化は OffsetAllocator(TLSF 型)に任せ、**詰め直しはしない**(v1)。断片化で新しいメッシュが入らないときは新しいアリーナを足す。
  統計(使用量・最大の空き・アリーナ数)を `stats` に出し、レベルの出入りを繰り返す計測で詰め直しの要否を決める。

### 3.6 RT
- BLAS は GPU VA(アリーナのバッファ + 基点 + 32 + baseVertex × stride)= 変更は基点の足し算だけ。
- BLAS のキャッシュ(メッシュで引く・(バッファ, Serial) で失効)は**変えない**: 詰め直しをしない(§3.5)ので、同じ Serial のメッシュの
  配置は変わらない。詰め直しを入れるなら、そのとき Serial を新しくする(= 失効する)契約にする。

### 3.7 所有・寿命・失敗
- `GeometryArenaSystem` を `RenderMeshSystem` が持つ(メッシュより後に作り、全メッシュの解放後に壊す)。アリーナの SRV の表は
  `PerView` の定数で渡す(描画単位で一様)。
- アリーナはグラフへ 1 回 import し(MeshStreamer のプールと同じ)、アップロードのコピーと読み手の間のバリアは既存の「公開パス」の規則に従う。
  ただし今の公開パスは「インデックスは別バッファ」として `IndexRead` を外している(MeshStreaming.md の公開パス / MeshStreamer.cpp:28)。
  アリーナはインデックスバッファとしても使う(レガシー描画の IBV・BLAS)ので、**公開アクセスに `IndexRead` を足す**。
  G1 の検証に「アップロード直後のフレームでレガシーのインデックス描画だけを行う」テストを加える(GBV / デバッグレイヤでバリア漏れを拾う)。
  動的アリーナ(G3)の GPU 書き込み → 読みは書き手のパスの書き込み宣言で依存を張る。
- 7 本(種類 0..6)を使い切ったら: メッシュのロードを失敗にしてエラーログ(既存のリソースのロード失敗と同じ経路。黙って描かない)。
- ページ化メッシュの根とページは**同じアリーナ**に置く(ページの位置は根からの相対で保存しているため。G4 で複数アリーナにするときの規則)。

## 4. 段階

**どの段も「移行前のビルドで撮った画像と一致」で確かめる**(RenderCheck の通常画像 + クラスタ表示 + RT。全常駐とストリーミングの比較だけでは、
両方が同じように誤読する壊れ方を検出できない)。加えて**形状の読み出しテスト**(RendererTests、G0 で追加): 基点の違う複数のメッシュ
(非ページ・ページ化・スキン・差し替え)について、GPU で位置・法線・UV・追加属性・植生ストリーム・メッシュレットのヘッダ・RT のインデックスを
読み戻し、CPU の期待値と比べる。基点の足し忘れはここで落ちる。

| 段 | 内容 | 確かめ方 |
|---|---|---|
| G0 | `GeometryRef` と `GeometryAddress`(種類 7 = SRV 直接)を入れ、**全読み手を移す**。書き手は全員「種類 7 + 今の SRV」を書く = 意味は変わらない | 形状の読み出しテスト + 画像一致(移行前と exact)。DXIL 検査 |
| G1 | 静的アリーナ(1 本)。非ページの静的メッシュとページ化メッシュのプールをアリーナにし、範囲 SRV を外す。レガシー描画・RT・エフェクトも基点で。**静的メッシュを指す GPU 生成の植生テンプレート**(`MeshletScene.cpp:342` → `FoliageFeature.cpp:980` → `FoliageScatterGen.slang:289,303`)も**同じ段で**アドレスへ移す(種類 7 = 基点 0 のままだと、アリーナ内の別の形状を読む) | 同上 + mesh-streaming の全シナリオ + 植生のテスト / RenderCheck |
| G2 | 動的アリーナ(スキン・地形 / 海の差し替え) | 同上 + スキン / 地形 / 海のテストと RenderCheck |
| G3 | 種類 7 の逃げ道を外す(書き手が残っていなければ)。複数アリーナ(上限超え)。計測(AMD があれば) | 512MB を超える合成シーンのテスト・アリーナが 1 本の構成で nonuniform が消えたことを DXIL で確認 |

各段の終わりで `nonuniform` が残る場所を数え、AGENTS.md §4 の例を更新する。

## 5. 採らなかった案

- **StructuredBuffer<uint4> のビュー(2^27 × 16B = 2GB)で 1 本にする**: 512MB の壁は越えるが、全読み手を 16B 単位の読みに直す
  必要があり、`ByteAddressBuffer` の任意オフセット読みと合わない。複数アリーナ(番号 3bit)で足りる。
- **アリーナを伸ばす(作り直す)**: 全インスタンスのオフセットと BLAS が無効になる。足す方が単純。
- **レコードの意味を一度に変える(逃げ道なし)**: 5 つの書き手(GPU 上の植生を含む)を同じ段で移す必要があり、途中の段で検証できない。
- **メッシュごとの SRV を残して nonuniform を付ける(今のまま)**: 正しいが、DXC -O1 の印落ち・付け忘れの種が残る(AGENTS.md §4)。

## 6. 未決(ユーザー判断)

1. 着手の優先度(G1 だけでも nonuniform の大半が消える)。
2. 動的アリーナ(G3)まで進めるか。スキンの出力は今インスタンスごとの ping-pong で、アリーナにすると寿命管理が増える。
3. アリーナ 1 本の大きさ(静的 256MB / 512MB?)。メモリ予算(VideoMemoryBudget.md)との関係。
