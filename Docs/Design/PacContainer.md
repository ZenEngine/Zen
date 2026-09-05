# .pac コンテナ設計(cooked pack)

作成: 2026-08-21。対象: cooked product を 1 ファイルへまとめるパックコンテナ(AssetSystemV2 §9 で
「枠のみ確保」とした IoStore 相当の実装設計)。真実源: 本書 + `AssetSystemV2.md`。

---

## 0. 目的とスコープ

**目的**: スタンドアロン実行(エディタ非接続)の配布形。数千個の loose `.znasset` を
1 ファイルへまとめ、open コスト・シーク・インストールフットプリントを削減する。
決定性 cook(原則 7)を前提に**チャンク差分パッチ**の土台にもなる。

**スコープ規律**:

- 対象は **cooked product のみ**。source(.znasset)は対象外(authoritative は source control)。
- エディタ/開発イテレーションは現行の loose cooked(`Intermediate/Cooked/<guid>.znasset`)を
  **そのまま維持**する。.pac は追加のマウント面であり、既存経路の置換ではない。
- .pac は**派生物**(いつでも捨てて cook 済み product から再生成可能)。履歴に入れない。

---

## 1. 形式の基本決定: ファイルアーカイブではなくチャンクストア

2 案の比較:

| | A. アーカイブ型(zip 同形: .znasset を丸ごと連結) | B. チャンクストア型(IoStore 同形) |
|---|---|---|
| 実装 | 最小(既存 reader に offset を足すだけ) | TOC 設計が要る |
| streaming/residency | ファイル粒度で固定(mip/page 単位が失われる) | チャンク=residency 単位のまま |
| dedup | 不可 | ContentHash で機械的 |
| パッチ | ファイル単位差分 | チャンク単位差分 |

**決定: B(チャンクストア)**。product は既に「payload blob + bulk チャンク群」に分割済みで、
チャンクが residency/streaming の単位(§5 product 設計)。この単位を保存形でも保つ。
ただし v1 実装の読み口粒度は既存 3 操作(header / payload / bulk chunk)に一致させ、
ランタイム側の意味論は変えない。

---

## 2. ファイルレイアウト

**物理形 = TOC 分離+データパーティション**(決定・2026-08-21。コンソールをターゲットに
含めるため)。UE pak→IoStore の教訓は 2 層に分けて読む: 論理面(①パス文字列 TOC →
ChunkId 直引き ②可変ブロック → 一様チャンク)は本設計が初版から採る側。物理面
(.utoc/.ucas 分離+パーティション)の動機 — cert のファイルサイズ上限・パッチ提出単位の
ファイル分割・プラットフォーム IO API との相性 — は**コンソールを出す時点で既定要件**に
なるため、逃げ道予約ではなく v1 の唯一の物理形とする(単一ファイル形との 2 形態併存は
テスト面積が倍になるのでやらない)。

```
<name>.pactoc                     … TOC(小・mount 時に全読み常駐)
<name>.pac / <name>_1.pac / …    … データパーティション(サイズ上限で分割)

[.pactoc]
  [PacHeader]   64B 固定
    magic 'ZPTC' / formatVersion / flags
    profile(PlatformProfile 文字列 or ハッシュ)
    containerId(Guid。パーティションとの対検証キー)
    contentStamp(ビルド入力の合成ハッシュ=パッチ比較キー)
    partitionCount u16 / partitionMaxSize u64(ビルド設定の記録)
    tocHash(xxHash128。ヘッダ以降の自己検証)
  [ChunkTable]  { offset u64, compressedSize u64, rawSize u64, codec u16, partition u16,
                  pad u32, contentHash 16B } × n
  [AssetTable]  AssetId(16B)昇順ソート → 二分探索
                { assetId, assetTypeId u32, metaChunk u32, payloadChunk u32,
                  bulkChunkFirst u32, bulkChunkCount u32 }
  [Debug]       名前表など診断用(shipping では strip 可)

[.pac(各パーティション)]
  [PartitionHeader] 32B 固定 { magic 'ZPAD' / formatVersion / containerId / partitionIndex u16 }
  [ChunkData…]      チャンク本体の連結。各チャンク先頭は kChunkAlign(4KiB)整列
```

- **対検証**: mount は .pactoc を読み、partitionCount ぶんの .pac を open して
  `containerId`+`partitionIndex` を照合(片方だけ差し替わった事故・コピー漏れを即検出)。
  チャンク内容の検証は ChunkTable の contentHash(読み出し時はデバッグビルドのみ照合。
  shipping は事故検出をプラットフォームのパッケージ整合性に委ねる)。
- **パーティション分割規則**: チャンクは初出順に詰め、`partitionMaxSize`(既定 4GiB・
  プラットフォーム別に設定可)を超える直前で次パーティションへ。チャンクは
  パーティション境界をまたがない。分割は決定的(同一入力 → 同一分割)。

- **1 アセット = meta チャンク + payload チャンク + bulk チャンク n 個**。
  - meta チャンク = ZNAS envelope のヘッダ+セクション群(ImportMap/RegistryMeta/CustomVersions/
    BulkIndex)を**そのままのバイト列**で格納(payload/bulk 本体を除く)。既存の envelope reader を
    メモリ上で再利用でき、二重実装しない。BulkIndex の各行は pack 時に
    `kind=ContentHash` へ書き換える(ファイル内 offset は pac では無意味なため)。
  - payload / bulk = 元ファイルの該当バイト範囲を 1 チャンクずつ。
- **チャンク identity = ContentHash(xxHash128)**。AssetTable→ChunkTable は index 参照
  (product blob と同じ「アトミック再生成なので index ずれ無し」の理屈)。
  同一 hash のチャンクは 1 本に dedup(共有テクスチャ mip・同一 DXIL 等)。
- **圧縮はチャンク単位**(codec は既存 `AssetCodec` enum。v1 は None、Zstd を最初の実装対象)。
  ContentHash は**非圧縮バイト列に対して**計算(dedup とパッチ比較を codec 非依存にする)。
- **決定性**: AssetTable は AssetId 昇順、ChunkTable は初出順(AssetId 昇順走査で定まる)。
  同一入力集合 → .pactoc+全パーティションがバイト同一(原則 7 の延長。
  CI で 2 回 pack → バイト比較)。

---

## 3. ランタイム: IO seam(IAssetStore)

現状、ローダスレッドは `AssetFile.h` の path ベース自由関数を直呼びし、path は
`AssetCatalog`(Guid→絶対パス)が供給する。ここが唯一の継ぎ目なので、粒度をそのまま
インターフェース化する:

```cpp
// ZnEngine/Assets(ローダスレッドから呼ばれる。実装はスレッドセーフ read-only)
class IAssetStore
{
    virtual bool Contains(const AssetId& id) const = 0;
    virtual bool ReadHeader(const AssetId& id, AssetFileHeader& out) const = 0;
    virtual bool ReadPayload(const AssetId& id, const AssetFileHeader&, ProductStorage& out) const = 0;
    virtual bool ReadBulkChunk(const AssetId& id, const BulkChunkRef&, std::vector<std::byte>& out) const = 0;
};
```

- **LooseFileStore**: 現行実装のラップ(AssetCatalog + AssetFile 自由関数)。挙動不変。
- **PacStore**: mount 済みコンテナ群。mount 単位は `.pactoc`(全読みして常駐 —
  AssetTable+ChunkTable は数 MB オーダー。mmap 化は将来)+ 全パーティション open と
  対検証(§2)。パーティションのファイルハンドルは open しっぱなし+pread 相当
  (`ReadFile` + OVERLAPPED offset)でシーク状態を持たない。プラットフォーム別 IO API
  への差し替え点はこの読み 1 箇所に閉じる。
- ResourceManager は **store スタック(後着優先)**を持つ:
  `loose(dev override)→ patch → base` の順に `Contains` を引く。
  `RegisterAssetPath` は LooseFileStore への供給として現状のまま生きる
  (エディタ IPC 経路は無改造)。
- 供給: スタンドアロン起動は `--pac=Build/Paks/base.pactoc`(複数指定可・後勝ち)。
  EngineLoop 初期化で mount。

residency(EvictCpuBulk → EnsureCpuBulk の再取得)は ChunkRef 経由の再読みなので、
store 抽象に乗せればそのまま動く(BulkIndex が ContentHash 化されても PacStore は
hash→ChunkTable で解決)。

---

## 4. ビルド(pack 工程)

- 実装は C#(cook 側の言語。envelope/manifest reader が既にある)。
  `zen pack --profile windows-dx12 --roots <scene.znasset|guid…> --out Build/Paks/base`
  (出力 = `base.pactoc` + `base.pac`(+超過ぶん `base_1.pac` …)+ `base.pacmanifest`)
- 入力集合 = ルート集合から **product ImportMap(Hard/Soft/Streaming)の閉包**を辿って収集。
  未 cook / stale は pack 前に cook(AssetPathResolver の cook-on-resolve をそのまま駆動)。
  EditorOnly は product に存在しないので考慮不要。
- 収集順・格納順は §2 の決定性規則。dedup は pac 内のみ(cross-pac dedup は非目標 §7)。
- 出力は AtomicPublisher(temp→検証→rename。**公開順はパーティション → 最後に .pactoc**
  — TOC の存在 = コンテナ完成のコミットマーク)。隣接 `.pacmanifest`(含有 AssetId 一覧+
  contentStamp+チャンク統計)を書き、Size Map / パッチ diff ツールの入力にする。

---

## 5. パッチ(枠の確保のみ・v1 非実装)

- mount 優先度で **AssetId 単位の上書き**が既に成立(patch.pac が後勝ち)= 最小のパッチ形。
- チャンク差分パッチ(base に既在の ContentHash チャンクを patch から省く)は、
  ChunkTable に hash が入っている時点で**フォーマット変更なしで後付け可能**
  (AssetTable の chunk 参照を「他 pac の hash 解決」へ拡張するだけ)。実装は出荷物が
  存在してから。

---

## 6. DirectStorage / ハードウェアデコンプレッション整合

チャンクストア形を選んだ時点で構造的に整合する(検証済みの対応関係):

| DirectStorage 側の前提 | 本設計の対応 |
|---|---|
| リクエスト = file+offset+size → destination | ChunkTable 行がそのままリクエスト記述子(TOC 常駐・open/パース工程なし) |
| デコンプレッションはリクエスト単位で独立 | チャンク間で圧縮コンテキストを共有しない(§2。ソリッド圧縮は将来も採らない=**契約**) |
| GPU 行きと CPU 行きで最適 codec が違う | codec は per-chunk フィールド。bulk=GDeflate/HW codec・payload/meta=Zstd の混載が enum 追加だけで可能 |
| 1 リクエスト = 1 アップロード単位が理想 | bulk チャンク=residency 単位(mip 群/meshlet page)。**cook は「1 bulk チャンク=1 GPU アップロード単位」を保つこと=契約** |
| ファイルは open 済みハンドルへ発行 | パーティション常時 open。`IDStorageFile` への差し替えは PacStore の読み 1 箇所 |

**整合しない点(将来手当て・pac ではなくランタイム seam 側)**:

- `IAssetStore` の同期 pull(`ReadBulkChunk` → vector)は CPU 経路の表現。DirectStorage の
  本体価値(バッチ投入+VRAM 直行で CPU コピー/ステージング省略)を取るには、
  **バルク読みだけ**非同期リクエスト形への拡張が要る(destination に GPU 資源を渡し
  fence 完了。bridge/RenderTextureSystem の改修とセット)。meta/payload の小物読みは
  CPU 経路のままが正しい(極小リクエストは DStorage でも非効率)—
  分担線がチャンク種別と一致しているので、拡張は追加であって置換にならない。
- ContentHash は非圧縮バイト列に対する定義(§2)なので、codec を GDeflate へ
  差し替えても dedup・パッチ比較は不変(再 cook 不要、再 pack のみ)。

---

## 7. 非目標(v1)

- 暗号化・署名・改竄検出(tocHash は事故検出のみ。コンソールのパッケージ暗号化は
  プラットフォームのパッケージング層に委ねる — 独自暗号を重ねるのは要求が確定してから。
  PacHeader flags に将来ビットの余地だけある)
- DirectStorage / コンソール固有 IO API の本格対応(§6 の契約 2 点+async 拡張点の
  確保まで。実装は対象機確定後)
- cross-pac チャンク dedup / 差分パッチツール(§5 の枠のみ)
- on-demand streaming(TOC 手元+データリモート。物理分離済みなので障害はない・要求もない)
- texture mip / meshlet page の**選択的** streaming(チャンク粒度は既に一致。
  residency manager 側の課題であり pac の課題ではない)
- source .znasset の pack(対象外を再掲)

---

## 8. 実装計画

```
P0  IAssetStore seam(1〜2 日)
    LooseFileStore 抽出・ResourceManager/ローダを store 経由へ。挙動不変・既存テスト green
P1  フォーマット + PacWriter(C#)
    'ZPTC'/'ZPAD' レイアウト凍結・zen pack(閉包収集+決定性順+パーティション分割)・
    golden fixture + 決定性テスト(2 回 pack バイト比較)+ 分割境界テスト
    (partitionMaxSize を小さく設定して複数パーティションを人工的に作る)・.pacmanifest
P2  PacStore(C++)+ スタンドアロン検証
    .pactoc mount/対検証/二分探索/ChunkRef 解決・--pac 起動・Sponza を pac だけで表示
    (エディタ非接続・loose 無しで完走が到達基準)
P3  複数 mount 優先度 + Zstd
    patch 後勝ちの実機確認・チャンク圧縮(ZenDeps へ zstd 追加)・圧縮有無の golden
```

## 9. Open Questions

1. profile の複数同梱(1 コンテナ = 1 profile を推奨。マルチプラットフォーム同梱は非目標で良いか)。
2. TOC の Debug 名前表を shipping で strip するか(診断価値 vs サイズ。推奨: flags で両対応)。
3. Zstd の辞書学習(小チャンク多数に効く)— 計測してから。
4. partitionMaxSize の既定値(仮 4GiB)— 対象コンソールの cert/パッチ配信推奨値が判明した
   時点でプラットフォーム profile 側の設定に落とす。
5. コンソールの IO API(DirectStorage 相当)がチャンク整列/圧縮形式に課す要件
   (GPU デコンプレッション対応 codec 等)— 対象機が確定してから AssetCodec へ追加。

## 10. アーカイブビューア(PakExplorer)— .pac の読み口を差す土台

2026-09-04。`Engine/Sources/Editor/ZenEditor.PakExplorer`(独立 exe `zen-pakexplorer`)。
Drag&Drop でフォルダツリー+ファイル一覧+詳細+hex プレビューを見せるエクスプローラ風ツール。
現状の実装形式は UE .pak(v1〜v11、暗号化/Oodle は検出のみ)。目的は「.pac 実装前に UI と
形式の継ぎ目を先に固める」こと。

- **形式非依存の契約**: `Archive/IArchiveFormat`(判定 `CanOpen(ArchiveProbe)` + `Open`)と
  `IArchiveDocument`(`Entries` / `Properties` / `ReadEntry`)。UI(VM)はこの 2 つと
  `ArchiveEntry` しか見ない。判定は先頭/末尾 4KiB の magic で行い、拡張子は優先順にだけ使う
  (同じ ".pak" でもエンジンごとに中身は別物)。
- **追加手順**: 形式 1 個 = `IArchiveFormat` 実装 1 個。`App.axaml.cs` の
  `ArchiveFormatRegistry.Register(...)` に 1 行足す。.pac の場合は `.pactoc` を magic 'ZPTC' で
  判定し、`AssetTable`→`ChunkTable` を `ArchiveEntry`(Path=AssetId or Debug 名前表)へ写す
  実装を `PacContainer/` に置く。
- **共有部品**: ダイアログ契約 `ZenEditor.Mvvm.IFileDialogService`(実装
  `ZenEditor.UI.StorageProviderFileDialogService`)はエディタ本体(AppModule で DI 登録)と
  同じもの。テーマは `avares://ZenEditor.App/Themes/ZenDarkTheme.axaml` を参照(UITests と同じ前例。
  テーマを独立プロジェクトへ切り出したら App 参照を外す)。
- **fixture**: UnrealPak が無い環境向けに `UnrealPak/PakWriter`(v8/v11、None/Zlib)を同梱。
  `zen-pakexplorer --make-sample <out.pak> [--mount <mp>] [--flat]` でサンプル生成。
  round-trip は `ZenEditor.Tests/PakExplorerTests.cs`。実機 pak(UE 製)での目視は未。
