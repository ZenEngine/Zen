# PipelineLibrary — PSO バイナリの保存と再利用

## 目的

PSO(パイプラインステートオブジェクト)の生成はドライバのコンパイルを含み、1 本あたり数 ms〜数十 ms、物によっては秒単位かかる。
同じ記述の PSO を**別のデバイス・別の起動**で作り直すたびにこのコストを払っている。

- RendererTests(Debug)では PSO 生成が全体 371 秒のうち 158 秒(8,479 本。うち 8,275 本は同じバイトコードの作り直し。2026-10-06 計測)。
- ドライバの暗黙のシェーダキャッシュは当てにならない(同プロセス内の作り直しでも 1 本 18ms のまま。キャッシュ容量 5GB の
  追い出しで実行ごとに別のテストが約 15 秒遅くなる揺れも観測)。
- 製品でも、エディタ・RenderCheck・ゲームの起動で毎回 PSO を作り直している。

ドライバがコンパイルした PSO のバイナリを**アプリ側で保存して再利用する**仕組みを RHI に足す。D3D12 では `ID3D12PipelineLibrary1`、
Vulkan を足すときは `VkPipelineCache` が同じ形をしているので、RHI の抽象はその最小公約数にする。

## 他の仕組みとの関係

```
Renderer  PsoCache(記述 → ハンドルの重複除去。同一記述を 1 つに畳む)
   ↓ ミス
RHI       PipelineLibrary(本書: アプリが持つ PSO バイナリ。CreateXxxPipeline の中で先に探す)
   ↓ ミス → CreatePipelineState
ドライバ  暗黙のシェーダキャッシュ(Advanced Shader Delivery の PSDB はここに入る)
   ↓ ミス
          実機コンパイル(ヒッチ)
```

- **PsoCache** は変えない。PipelineLibrary は `Device::CreateXxxPipeline` の内側で働くので、PsoCache / MaterialShaderCache / UI の
  どの呼び手にも自動で効く。
- **Advanced Shader Delivery(ASD)** は別の層(ドライバのキャッシュをストアが配る PSDB で温める。アプリのコードは変わらない)。
  ASD のある環境では初回起動の価値が薄れるが、Vulkan・Xbox PC アプリ以外のストア・開発機・ドライバキャッシュの追い出しには本書の仕組みが効く。
  両者の入力(PSO の記述)は同じなので、記述が RHI に入る場所(`CreateXxxPipeline`)を 1 か所に揃えておく。将来の
  「使う PSO の一覧」(先回り生成・SODB の書き出し)もここに足す。
- 本書の仕組みは**初回のヒッチを消さない**(キャッシュに無い PSO は従来どおり実機コンパイル)。それは一覧による先回り生成か ASD の領分。

## 設計

### RHI(`ZnRhi`)

```cpp
/**
* PSO バイナリの保存先。デバイスは生成時にここから読み、破棄時にここへ書き戻す。
* 中身はバックエンド固有の不透明なバイト列(D3D12 = ID3D12PipelineLibrary の Serialize 結果)。
* 所有は呼び手(EngineLoop / テストの Main)。デバイスより長生きさせること。
*/
class ZNRHI_API PipelineLibraryStore final
{
public:
	[[nodiscard]] Span<const std::byte> GetData() const noexcept;
	void SetData(Array<std::byte> data);     // ファイルから読んだもの / デバイスが書き戻したもの
	// ファイル I/O はここでは持たない(RHI はバイト列だけ)。読む・書くのは呼び手。
};

struct DeviceDesc final
{
	...
	/**
	* PSO バイナリの保存先。null のときは SetDefaultPipelineLibraryStore で登録したプロセス既定(未登録なら無し)。
	* 既定があっても使いたくないデバイスは disablePipelineLibrary = true(「無効」と「既定を使う」を null で兼ねない)。
	*/
	PipelineLibraryStore* pipelineLibraryStore{ nullptr };
	bool disablePipelineLibrary{ false };
};

/** プロセス既定の store(テスト exe の Main / EngineLoop が登録。store を壊す前に nullptr で解除する)。 */
ZNRHI_API void SetDefaultPipelineLibraryStore(PipelineLibraryStore* store) noexcept;
```

- どの store を使ったか(明示 / 既定 / 無し)と、読んだバイト数・当たった本数はデバイス生成・破棄時に Info ログへ出す
  (隠れた状態で挙動が変わらないようにする。AGENTS.md §7)。

- **D3D12 の実装**(`DeviceD3D12`)
  - `Init` で `D3D12_FEATURE_SHADER_CACHE` の `D3D12_SHADER_CACHE_SUPPORT_LIBRARY` を見る。**非対応ならライブラリを無効**にして
    従来の生成だけにする(Info ログ)。対応なら `ID3D12Device1::CreatePipelineLibrary(store の bytes)` を呼ぶ。
    失敗(`D3D12_ERROR_ADAPTER_NOT_FOUND` / `D3D12_ERROR_DRIVER_VERSION_MISMATCH` / `E_INVALIDARG` = 別の GPU・ドライバ更新・壊れたデータ)は
    **空の bytes でもう一度作って続行**し、理由を Info ログに出す(正しさには影響しないので失敗にしない)。空でも失敗したら無効化。
  - ライブラリに渡したメモリはライブラリの寿命中有効でなければならない(D3D12 の契約)ので、デバイスが bytes を**コピーして保持**する。
  - `CreateGraphicsPipeline` / `CreateMeshPipeline` / `CreateComputePipeline`:
    1. 記述から**名前**(下記)を作る。
    2. `LoadGraphicsPipeline` / `LoadPipeline`(mesh = ストリーム) / `LoadComputePipeline` を試す。当たればそれを使う。
    3. 外れたら従来どおり `Create*PipelineState` し、成功したら `StorePipeline(名前)` して「このデバイスで新しく作った PSO」の一覧
       (名前 + `ID3D12PipelineState`)に覚える。`Load*` の失敗は戻り値で原因を区別できない(名前が無いときも記述不一致でも
       `E_INVALIDARG`)ので、どれも**通常のミス**として扱う。ミスの後の `StorePipeline` が**同名重複**(`E_INVALIDARG`)で失敗したら、
       「同じ名前で記述が違う PSO が既にある」= 名前の入力漏れかハッシュ衝突なので Warning ログ(単一スレッド契約なのでこの組み合わせで判定できる)。
       それ以外の `StorePipeline` の失敗(メモリ不足など)は無視する。
  - **書き戻し**(`~DeviceD3D12`、スロット破棄の前): store は世代番号を持ち、デバイスは読んだときの世代を覚える。
    - 世代が変わっていなければ、自分のライブラリを `Serialize`(読んだ内容 + 新規分を含む)して `store->SetData`。
    - 世代が変わっていれば(同時に生きていた別のデバイスが先に書いた)、**store の今の bytes から一時ライブラリを作り、自分の新規分を
      `StorePipeline` で足してから `Serialize`** する(D3D12 にライブラリ同士の merge は無いので、こちらで合流させる)。
    - 新規分が 0 本なら書き戻さない。`Serialize` の失敗、合流用の一時ライブラリが store の bytes から作れない(非互換・破損)ときは
      Warning ログで store を触らない(次のデバイスがその bytes を読んで同じ判定をし、空から作り直す)。
    - これで「A・B を同時に作り、A→B の順に破棄しても両方の PSO が残る」。
  - **名前**(= ID3D12PipelineLibrary のキー、`LPCWSTR`): `PsoCache` と同じ方式の 128 ビット内容ハッシュ(メンバ単位 FNV-1a。
    シェーダは中身を流し込む。debugName は含めない)に、**デバイスの検証フラグ(`D3D12_DEVICE_FLAGS`)**と**グローバルルートシグネチャの
    シリアライズ結果のハッシュ**を混ぜ、32 桁の 16 進にする。
    - 検証フラグを混ぜる理由(保守的な判断): GPU-based validation は PSO の計測用の派生物を持つ。既定ではコマンドリストで初めて使うときに
      作る(先行生成の設定もある)ので、保存されるバイナリに計測が混ざるかは**未確認**。確認するまでは、検証の構成が違うデバイス同士で
      バイナリを共有しない(当たらなくなるだけで害は無い)。
    - ルートシグネチャを混ぜる理由: 記述に含まれないが PSO の一部。変えたら別の PSO。
  - ハッシュの計算は `PsoCache` の `DescHasher` を RHI へ移す(`ZnRhi/PipelineDescHash.h`)。PsoCache はそれを使う(二重実装にしない)。
    **記述の全メンバを流し込む。** 現行の `DescHasher` は `DepthStencilDesc` の深度 3 項目だけでステンシル 5 項目
    (`stencilTestEnable` / 読み書きマスク / 表裏の `StencilFaceDesc`)を漏らしている(今は Renderer / UI にステンシルを使う呼び手が無く
    表面化していないが、同一視される = 既存の潜在バグ)。移す際に直す。記述に項目を足したらハッシュにも足す(レビュー観点に書く)。
- **Null バックエンド**: 何もしない(store を無視)。
- **スレッド**: `CreateXxxPipeline` はリソースオーナースレッドだけ(既存の契約)。ライブラリにロックは足さない。
- **PIX / Tracy**: 影響なし。

### 呼び手

- **テスト exe**(RendererTests / RhiTests / RenderIntegrationTests …): `Main.cpp` で `PipelineLibraryStore` を 1 つ作り、
  `rhi::SetDefaultPipelineLibraryStore(&store)` で**プロセス既定**として登録する。`rhi::CreateDevice` は
  `desc.pipelineLibraryStore == nullptr` のとき既定を使う。各フィクスチャ(約 40 か所)は変更不要。
  ディスクには書かない(プロセス内で前のデバイスから次のデバイスへ渡すだけ)。
  - 既定の登録は Main の明示的なコード(環境変数や隠れた状態ではない。AGENTS.md §7)。
- **製品 / エディタ**(`EngineLoop`。本書の範囲外 = 次の段階): 起動時に `<プロジェクト>/Saved/PipelineCache/<backend>.bin` を読んで
  store に入れ、終了時に書き戻す。ファイルにはヘッダ(マジック・フォーマット版・ベンダー / デバイス ID・ドライバ版・サイズ)を付け、
  合わなければ丸ごと捨てる(D3D12 自身も検査するが、先に捨てるほうが速く、ログに理由が残る)。

### 期待する効果(RendererTests、Debug。条件付きの見積もり)

- 計測(2026-10-06、GBV 範囲見直し前の構成、全体 371 秒): PSO 生成 158 秒 / 8,479 本。うち「同じシェーダのバイトコードで作り直し」8,275 本・153 秒。
- 本書のキーはシェーダに加えて固定機能状態・検証フラグ・ルートシグネチャを含むので、当たる本数は 8,275 本より少ない(未集計)。
  また CachedPSO で測った 2.6ms(compute のみ)を `LoadPipeline` に置き換えており、graphics / mesh と Serialize のコストは未計測。
- 上限として 153 秒 → 約 22 秒(約 130 秒短縮)、実際はそれより小さい。実装後に同じ exe で測って本節を実測値に置き換える。
- ドライバキャッシュの追い出しによる揺れ(+15 秒 × 数本)が消えるかも、実装後に確かめる。

## テスト

- `RhiTests`(統計 API `Device::GetPipelineLibraryStats()` = { loaded, stored } を 1 つ足す。壊したら落ちる条件を書く):
  - `PipelineLibrary.AllKindsLoadOnSecondDevice`: store 付きで device A を作り graphics / mesh / compute を 1 本ずつ作って破棄 →
    同じ store で device B を作り同じ記述で 3 本作る → `loaded == 3`(1 種類でもロードを壊すと落ちる)。
  - `PipelineLibrary.ConcurrentDevicesKeepBothAdditions`: 空の store から A・B を同時に作り、A に X・B に Y を作らせ、A → B の順に破棄 →
    C で X・Y とも `loaded`(合流を壊すと落ちる)。
  - `PipelineLibrary.RetainsAcrossThreeDevices`: A で X、B で Y(X は作らない)、C で X・Y とも当たる(読んだ内容を捨てる実装だと落ちる)。
  - `PipelineLibrary.DistinguishesEveryDescField`: 基準の graphics PSO と、ステンシル・ブレンド・ラスタ・フォーマットなど 1 項目ずつ変えた PSO を
    作り、全部が別の名前(`stored` が項目数ぶん増える。ハッシュの入力漏れがあると落ちる)。
  - `PipelineLibrary.ValidationLevelsDoNotShareButSameLevelHits`: Full で作った PSO は、別の Full デバイスでは当たり(Full 側の保存が
    壊れていないことの対照)、Disabled では当たらない。Disabled 同士でも当たる(対照)。Debug ビルドだけ(他の構成は検証なし)。
  - `PipelineLibrary.CorruptStoreRecoversOnNextDevice`: 壊れた bytes を入れた store で A を作り PSO を 1 本作って破棄 → B で当たる
    (壊れたら永久に無効にする実装だと落ちる)。
  - `PipelineLibrary.DisabledFlagIgnoresDefaultStore`: 既定 store を登録した状態で `disablePipelineLibrary = true` のデバイスは store を読まず書かない。
- 既存テスト全部(挙動は不変。速さだけ変わる)。RenderChecks(絵が不変)。

## やらないこと

- PsoCache の API 変更、非同期 PSO 生成、LRU。
- 「使う PSO の一覧」(先回り生成・SODB)。入口を揃えるだけ。
- Vulkan 実装(RHI の形だけ合わせる)。

## レビューの観点

- `GraphicsPipelineDesc` / `MeshPipelineDesc` / `ComputePipelineDesc` / `RasterDesc` / `DepthStencilDesc` / `RenderTargetBlendDesc` に
  メンバを足したら `PipelineDescHash` にも足したか(`DistinguishesEveryDescField` に項目を足したか)。

## 実装状況

- 2026-10-06: RHI(`PipelineLibraryStore` / `PipelineDescHash` / `DeviceDesc::pipelineLibraryStore` + `disablePipelineLibrary` /
  `SetDefaultPipelineLibraryStore` / `Device::GetPipelineLibraryStats`)と D3D12 実装、RhiTests 7 本、テスト exe
  (Renderer / RenderIntegration / Shading / RenderCore / Rhi)の Main での既定 store 登録まで。Null は常に無効。
  - 実装で分かったこと: **メッシュ PSO のストリームにトポロジ型(`PRIMITIVE_TOPOLOGY`)を入れないと `LoadPipeline` が「記述が一致しない」で
    当たらない**(同じデバイス・同じバイト列でも)。`D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE` を明示するようにした(Zen のメッシュシェーダは全部
    `outputtopology("triangle")`)。AS 未使用時に空の AS サブオブジェクトを置くのはやめ、ストリームから抜く。
  - `PsoCache` のハッシュを `PipelineDescHash` に置き換え、ステンシル 5 項目の漏れを直した。
- 実測(2026-10-06、Debug、RTX 3070、RendererTests 全体): 394 秒 → 270〜283 秒(2 回)。当たり 7,998 本 / 新規 481 本 / 記述不一致の警告 0。
  RhiTests 222 件・RenderCore 65・Shading 11・RenderIntegration 23 通過。
- 未着手: EngineLoop のファイル保存(製品 / エディタ)。
