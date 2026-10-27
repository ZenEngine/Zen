# Zen アセットシステム v2 設計

作成: 2026-07-17 / 改訂: 2026-07-18(一次資料 2 本を精読して反映)。
対象: source フォーマット / cooked フォーマット / ビルドパイプライン / ランタイム寿命 / エディタ索引。

参考にした系譜:
- UAsset+IoStore(UE)、O3DE(3種依存分離)、Bevy Asset V2(後付けの失敗事例と残課題リスト)
- **[Marcelis 2023]** David Marcelis, "Scaling Tools for Millions of Assets"(Guerrilla/GDC23)—
  Asset Indexer(400万ファイル・クエリ 16ms・5GB)/ GlobalStore(content-hash KV)/ VFS の三位一体
- **[Hagen]** Koray Hagen, "The Future of Scene Description"(Santa Monica)— SmSchema 全史:
  決定性の起源(パッチ=ディスク全量事件)/ document・section・frozen pointer / mmap ゼロデシリアライズ
  / source≈product 収束 / document store(外部参照解決の裁定)

---

## 0. 北極星と設計原則

**北極星**: 「小型 UAsset 型の source パッケージ + schema 生成 codec + IoStore 型の flattened product」。

原則(全決定はこれに従う):

1. **Identity は GUID が正準、path は副索引** — 現行方針の維持。Bevy の path-canonical の失敗
   (rename で参照が壊れる)を持ち込まない。
2. **metadata control plane / immutable data plane の分離** — 「何があるか・何に依存するか」は
   小さなメタデータとして payload を開かずに読める。重い bulk は不変チャンクとして別置。
3. **wire に焼かれるものは永続 ID のみ** — 型は TypeId、フィールドは FieldId、参照は AssetId+SubId。
   言語の型名・プロパティ名・path を wire に入れない(rename 耐性)。
   > **実装との差(2026-10-08 追記)**: source(ZTFS v2)は**フィールド名をキー**に書き、改名は alias(`ZNPROPERTY(Alias = 旧名)` /
   > `[ZnPropertyAlias]`)で読む。未知フィールドは保持せず警告付きで捨てる(`FieldTaggedSerializer`・C++ `FieldTaggedReader`)。
   > 明示の番号 FieldId(`ZNPROPERTY(Field = N)` / `[ZField(N)]`)は **廃止済み(2026-10-25、#124)**: HeaderTool は `Field=` を
   > エラーにし、product のレイアウトの版のハッシュも `名前:型:オフセット` だけから作る。フィールドの識別はすべて名前で、改名は alias
   > で受ける(Rust 版の zen-reflect と同じ)。Prefab の上書きのパスも名前(`FieldPath`。alias は保存時に現行名へ揃える)。
   > 本節と §3・§4 の FieldId の記述は当初の計画で、現行の真実ではない。
4. **source は編集可搬性、product は実行速度** — 同じ schema から用途別 codec を生成する。
   source = タグ付き(未知フィールド保持・migration 可)、product = relocatable blob(reflection 不要)。
5. **派生物は常に再構築可能** — cooked / index / キャッシュはいつでも捨てて作り直せる。
   authoritative は source(.znasset)と source control のみ。
6. **フォーマットは先に固める、インフラは痛みが出てから** — CAS 階層・pack コンテナ・分散 cook は
   本設計の「枠」だけ確保し、実装はスケールが要求した時。
7. **決定性は source だけでなく product の第一級要件** — 同一入力からの cook は
   **バイト同一**であること([Hagen] の教訓: 非決定な cooked はパッチがディスク全量になり、
   content-hash キャッシュ・差分配信・共有ビルドの全てを不可能にする)。
   禁止事項: 未初期化パディング / タイムスタンプ / ユーザー名・マシン名 / 絶対パス /
   イテレーション順の不定(map は必ずキー順)。**検証はテストで凍結**: 同一ソースを 2 回 cook して
   バイト比較(M0 から CI ゲート化)。

---

## 1. 現状の棚卸し(v1)

### 維持する(正しく選べている)

- ZNAS envelope(magic/GUID/型/schemaVersion/inputHash/payloadHash + SectionDir + bulk 分離)。
  C++/C# 完全一致レイアウト。`BulkChunkKind::ContentHash` が既に予約済み(CAS への布石)。
- GUID identity + AssetCatalog(Guid→path 副索引)。
- ResourceManager の世代管理(Invalidate→retire、zombie 耐性、DetachDependents)。
- ブリッジキャッシュ(Guid→GPU 実体)と Res* 純 CPU データの分離。
- cook-on-resolve の「エディタが焼き、ランタイムは cooked を読むだけ」という関係。

### 直す(v2 の対象)

| # | 問題 | 現状の根拠 |
|---|------|-----------|
| P1 | payload が **プロパティ名キー**のタグ付き形式 → rename が破壊的変更 | TaggedBinarySerializer(C#)が public property 名を書く |
| P2 | **依存込みロード完了が無い** — RequestLoad はルート decode で完了し Imports は waiter 無しで後続 | ResourceManager: ルート完了時に imports をキュー投入のみ |
| P3 | **Imports が Guid の羅列**で意味(hard/soft/streaming/期待型)を持たない | envelope の Imports/SoftRefs = `Guid[]` |
| P4 | payload 内オブジェクト(Prefab ノード・Material ノード)の**永続 ID 規約が型ごとにバラバラ** | Prefab は TargetRef で解決済みだが一般規約が無い |
| P5 | **cook 出力が非アトミック**(最終パスへ直接書く)+ 同一 GUID の並行 cook 直列化なし | MaterialCooker 等が OutputPath へ直書き、_gate はキャッシュ辞書のみ保護 |
| P6 | **BuildCookKey に settings/profile が入らない**(source+BakedSources+CacheStamp のみ) | AssetPathResolver.BuildCookKey |
| P7 | **process 依存が手動申告**(BakedSources)→ 申告漏れ = 静かな stale | IAssetCooker.BakedSources の契約コメント自身が明記 |
| P8 | Material の shader 依存が **ZnShaders 全体ハッシュ** → 正しさは保つが過剰再 cook | MaterialCooker(v8 で安全側に修正済み) |
| P9 | **CPU bulk が GPU upload 後も常駐**(residency 分離なし) | ResTexture がピクセル保持、ResourceManager が正本保持 |
| P10 | cook-on-resolve に**循環ガードなし** | resolve→cook→依存 resolve の連鎖に in-progress 検出が無い |
| P11 | Content Browser / 依存解析が **payload を開く**(metadata 索引なし) | Registry はあるが型共通 metadata に非ず |

---

## 2. Identity Plane

```
AssetId    = Guid(16B)                     … アセット(=パッケージ)の正準 identity。現行維持
SubId      = uint32                        … パッケージ内オブジェクトの永続 ID。0 = ルート。採番後は不変・再利用禁止
ObjectRef  = { AssetId, SubId }            … 外部からオブジェクトを指す唯一の形
ProductKey = { AssetId, PlatformProfile }  … cooked 成果物の identity(1 source → profile 数ぶんの product)
ChunkId    = ContentHash(32B)              … bulk チャンクの identity。保存場所の解決にのみ使う(参照には使わない)
```

- **参照は ObjectRef、内容は ChunkId** — 「どれを指すか」(不変 ID)と「中身がどこにあるか」
  (content hash)を混ぜない。UE が path/package 名で苦しみ、Decima/IoStore が hash 解決へ向かった教訓の合成。
- SubId は ExportMap(§4)の行 ID。削除された SubId は tombstone として schema に残し再利用しない。

### 参照の意味論(AssetRef)

```
RefKind : uint8
  Hard       … ReadyWithDependencies の合流対象。ロード保証あり
  Soft       … 未ロードでも親は Ready(遅延取得。ゲーム側が明示ロード)
  Streaming  … residency manager が必要時に要求(texture mip / meshlet page / audio 等の枠)
  EditorOnly … cook 時に除去(shipping の product には出ない)
```

v1 の Imports(=事実上 Hard)/ SoftRefs(=Soft)を、この 4 値を持つ単一 **ImportMap** に統合する(§4)。

### RefKind を「型」で表す —— 両言語の対応(設計・2026-09-18)

RefKind はアノテーションで指定しない(**型 = 意味**)。所有するか否かを型で分け、Dependency Visitor が
フィールド型から ImportMap を機械生成する。C++ とエディタで同じ分け方を使う:

| | C++(ランタイム) | C#(エディタ) | ImportMap |
|---|---|---|---|
| **所有する**(ロード保証・閉包に入る) | `TResourcePtr<ResTexture>` | `Texture2DAsset`(**実体を保持**) | Hard |
| **id のみ**(明示ロード・閉包に入らない) | `TResourceId<ResTexture>` | `AssetId<Texture2DAsset>` | Soft |

エディタ側で「所有 = `Asset` 派生の実体を保持するフィールド」とするのが要点。`AssetId<T>` は
**構造も意味も C++ の `TResourceId<T>` と同じ**(型付き・id のみ・直列化される・型なしへの暗黙変換あり)
なので、こちらが Soft 側に対応する。

**wire は変わらない**。所有フィールドも直列化されるのは `AssetId` 16B のみ(実体は焼かない)。
違うのは「C# の型が何か」と「誰が解決するか」だけで、ファイル形式に差は出ない。

#### ロードモデル: ヘッダ駆動のプリロード → 辞書引き解決

フィールドの解決時にロードを起こしてはならない(同期ブロックか、後段解決による一時 null かの
二択になり、どちらも筋が悪い)。**ヘッダの ImportMap がロード開始時点で必要な参照を全部持っている**
ので、ランタイムと同じ順序で処理する:

```
① ヘッダの ImportMap を読む(payload より前)
② Hard の import を非同期で全部ロード(AssetManager の _pendingLoads が重複を畳む)
③ 揃ってから payload をデシリアライズ
④ Asset 型フィールドの解決 = _assets の辞書引きだけ(ブロックしない・再帰しない)
```

④が単なるキャッシュ参照になるので、同期の `IPostDeserialize.OnAfterDeserialize` で解決してよい。

**ただしエディタとランタイムで「揃う」の深さが違う。順序が同じなだけで、同じモデルではない**:

| | hard 閉包を揃えた後の状態 |
|---|---|
| ランタイム | **完全に使える**(§1 の約束 1 = 半完成を見せない) |
| エディタ | **プロパティ payload が復元済み**。bulk(ピクセル/頂点)は遅延のまま(§7 の CPU residency 分離) |

エディタで「ロード済み = 使える」と仮定してはならない —— bulk は `AssetBulkData` がパスとチャンク位置だけ
保持しており、実データは触った時に読まれる。cook にとってはこれで過不足がない(cooker が重いデータを
必要とするのは**自分が cook している当のアセット**で、依存先ではない)。依存の実データが要る場合は
遅延 bulk がその時に読むので、払うのは必要になった分だけ。

**循環はこれで自然に解ける**。②は id で重複排除するので A→B→A は「B は既にロード中」で止まり、
④は payload 読み込み後の辞書引きなので相互参照が成立する。条件は **インスタンスをキャッシュへ
登録してから payload を読む** こと(存在ベースの解決。完成を待つと循環で止まる)。

#### 詰めるべき点

- **インスタンス同一性**: 解決は必ず `AssetManager._assets` 経由にする。新しく構築すると、同じアセットを
  参照する 2 つの文書で編集が分岐する。
- **失敗の面が変わる**: 壊れた `AssetId<T>` は「ただの id」で無害だが、`Asset` 型フィールドは **null に
  なりうる**。消費側がそれを扱う必要がある。
- **移行順序**: ①所有型のフィールドを導入 → ②自動ロードが要る既存参照をそちらへ移行 → ③**移行後に**
  `AssetId<T>` の既定を Soft へ倒す。③を先にやると自動ロードが一斉に止まる。

#### 現状(2026-09-18 時点の実装)

- ファイル形式(`AssetImportRow.kind`)・ランタイムの消費(`HardImportGuids`)・cook の依存導出
  (`AssetCookDriver`。Hard/Soft 問わず全て依存に含める)・エディタ索引(`AssetIndexService.Links`。
  Hard/Soft 区別なし)は **Soft を扱える**。
- **供給側が未実装**。`AssetDependencyVisitor` は C# のオブジェクトグラフを歩いて `AssetId` /
  `AssetId<T>` を Hard として積むだけで、Soft を積む枝が無い。各 cooker も `AssetRefKind.Hard` 固定。
  → **Soft の行は現在 1 つも書かれていない**。
- C++ 側は所有の signal(`kOwnsResource`)が `TResourcePtr` / `TResourceId` にあり、`ReflectedTypeDesc`
  とスキーマ JSON まで運ばれる。ただし ImportMap を書いているのはエディタなので、これだけでは
  Soft は出ない(cook 側の収集器が種別を保つ必要がある)。


---

## 3. Schema Plane

**新 DDL 言語は作らない。** 既存の二系統 reflection(C++ HeaderTool / C# reflected Asset 型)を
「単一真実源」に昇格させ、生成物を増やす。SmSchema の教訓は「型定義の中央化」であり「DDL への全投資」ではない。

```
真実源: C++ ZNCLASS/ZNPROPERTY(runtime 型)・C# Asset 型(editor 型)
追加するマーカー:
  ZNPROPERTY(Field = N)  /  [ZField(N)]   … 永続 FieldId(当初の計画。廃止済み: §0 原則 3 の追記)
  ZNCLASS(Schema = N)                      … 型の SchemaVersion(現行 schemaVersion を継続)

生成物(HeaderTool / C# source generator を拡張):
  - Source Codec(read/write。FieldId タグ付き・未知フィールド保持)
  - Dependency Visitor(AssetRef フィールドの機械列挙 → ImportMap 自動生成)
  - Migration フック(SchemaVersion N→N+1 の変換関数を型ごとに登録)
  - (段階導入)Product Writer / Product View(§5)
```

- FieldId の一意性・tombstone は生成時に検証(重複・再利用はビルドエラー)。
  (当初の計画。現行の source codec は名前キー + alias・未知フィールドは破棄。§0 原則 3 の追記を参照。)
- 型の同定は現行 TypeId(明示 wire ID)を継続。`std::any::type_name` 型の言語依存名は使わない(Bevy P 課題)。

### migration 筋肉を初日から作る(fixture corpus 規律)

UAsset の本当の優位は機構ではなく「25 年ぶんの migration 実績」。これは待たずに人工的に作る:

- **SchemaVersion を上げるたび、旧版の golden fixture をリポジトリへ永続保管**する
  (削除禁止。`TestData/SchemaCorpus/<Type>/v<N>.znasset`)。
- CI は corpus の**全世代 → 最新版への migration + 再保存 + 決定性比較**を常時実行する。
  「v3 のアセットが v9 のエディタで開けるか」が推測ではなくテスト結果になる。
- migration フックを書かずに SchemaVersion を上げると corpus テストが落ちる =
  **migration の書き忘れが構造的に起きない**。unknown-field 保持の実動作もここで検証される。

### 型の三態(XXXAsset / XXXProduct / ResXXX)

1 つのアセット種別は最大 3 表現を持ち、**ミラーではなく cook で繋がる別物**として扱う:

```
XXXAsset(C# source)──[cook]──> XXXProduct(C++ 宣言 = wire)<──読む── ResXXX(C++ runtime)
   authoring 形                    実行形レイアウトの定義              View + 寿命/residency
```

| | XXXAsset(source) | XXXProduct(wire 宣言) | ResXXX(runtime) |
|---|---|---|---|
| 言語/真実源 | C#(エディタ閉域) | C++(schema.json の源) | C++ |
| 中身 | authoring 完全形(グラフ・cook 設定・エディタ専用フィールド・source bulk) | runtime が要る**最小部分集合** | 生成 ProductView + identity + residency + 振る舞い |
| スキーマ進化 | 自由(FieldId。runtime 非影響) | ProductVersion=宣言ハッシュ(変更=再 cook) | — |

- **Asset⇄Product 間にフィールド対応の契約は無い** — 対応は cooker の変換ロジックのみ。
  同名フィールドが両側にあっても意味は別(source 寸法 vs profile クランプ後の cooked 寸法等)。
  ミラー保守ではなくデータフローなので同期義務が発生しない。
- **source ⊃ product が正常**(エディタの方がデータが大きい)。差分 = エディタ専用データで、
  境界を渡らない([Hagen] の strip 意味論)。ブラウズは索引/RegistryMeta、source bulk は
  編集時のみ遅延ロード、source=プロジェクト管理 / product=Intermediate(派生)。
- **ResXXX は薄いラッパに縮退**: 生成 View + AssetId + bulk residency + 型固有の振る舞いのみ。
  「ResXXX にシリアライズコードを書いてはならない」を規約とする。C# 側に ResXXX は存在しない。
- 型ペア(source TypeId → product TypeId)は **cooker が宣言**する。source だけの型
  (エディタ設定等)も product だけの型(procedural)も許す。

### 言語境界(C++ ランタイム ⇄ C# エディタ)の交換契約

v1 は envelope を C++/C# で**手ミラー**(AssetFile.h ⇄ AssetFile.cs 完全一致)しており、
v2 の product blob(offset/align 込みレイアウト)まで手ミラーにすると必ず壊れる。
v2 は「**境界を狭くし、渡るものは単一 schema 成果物から両側生成**」で解く。

**前提の効き方**: 「ランタイムは product しか読まない」(§5)により、言語境界を渡る
バイナリは 3 種に絞られる:

| 交換面 | 方向 | 契約方法 |
|---|---|---|
| envelope(ZNAS v2) | C# 書き ⇄ C++ 読み | 二重実装を許す(小さい・低頻度変更)+ **golden fixture 共有テスト** |
| source payload | **渡らない**(C# 閉域) | エディタが書きエディタが読む。C++ 側は検証 commandlet の最小 reader のみ(任意) |
| product payload + bulk | C#(cook)書き → C++ 読み | **手書き禁止。単一 schema 成果物から両側生成** |

**schema 成果物のパイプライン**(既存前例 = shader .g.h+static_assert / scripts.schema.json /
SchemaDump commandlet の一本化):

```
C++ ZNCLASS/ZNPROPERTY(runtime 型 = product レイアウトの真実源)
   │ HeaderTool(拡張)— ビルド時
   ▼
<Module>.schema.json   … TypeId / FieldId / enum 値 / product レイアウト
   │                     (field offset・align・FrozenPtr/RelSpan スロット・セクション構成)
   ├─→ C++ 生成: ProductView(.generated.h。offset 焼き込み・reflection 不要)
   └─→ C# 生成(source generator): ProductWriter / enum ミラー / エディタ表示用型情報
```

- **所有権の規則**: runtime が消費する型(Res*/product)は C++ が真実源。
  エディタ専用型(source の Asset 型)は C# が真実源で境界を渡らない。
  C# スクリプト型は現行どおり managed 側が schema 出力(既存フロー維持)。
- 現行の手ミラー(ZKey enum 等)も schema.json 経由の生成へ順次置換できる(副産物)。

**ドリフトの縦深防御**(生成が壊れた場合):
1. **ProductVersion = product レイアウト schema のハッシュ** — cook が焼き、`View::Open` が照合。
   不一致は読まずに再 cook 要求(クラッシュではなく自己修復)。
2. **golden fixture** — 正準バイト列をリポジトリに置き、C# writer / C++ reader の両テストが
   同一ファイルを検証(envelope・codec 用)。
3. 決定性テスト(原則 7)が 1・2 の前提(バイト比較の意味)を保つ。

**ビルド順序と bootstrap(鶏卵の回避)**:

```
ZenTools(HeaderTool)→ Engine C++(prebuild が schema.json を出力)→ Editor C#(source generator が読む)
```

- 一方向 DAG で循環しない: HeaderTool は **C++ をコンパイルせずテキスト解析**(成果物非依存)、
  editor generator は **schema.json ファイルのみ**に依存(エンジン DLL 非依存)、
  C++ 側は C# にビルド時依存しない(スクリプト schema は実行時 merge)。
- **schema.json はコミットしない**(派生物原則。順序は Verify.ps1/CI が強制)。
  schema.json 欠落時の editor ビルドは「先に Engine をビルドせよ」の明示エラー。

**editor⇄runtime のスキーマスキュー対策**(循環ではなくループの芽):
片側だけ再ビルドすると「runtime が新 ProductVersion を要求 → 旧 editor が旧版を焼く → 再要求」の
無限ループになり得る。二段で遮断する:
1. **再 cook 要求に期待 ProductVersion を載せる** — cooker は自 writer の version と照合し、
   不一致なら**焼かずに**「スキーマ不一致。両方を再ビルド」をエディタ UI へエラー表示。
2. **IPC Hello でスキーマハッシュ集合を交換** — 接続時に不一致を検出してバナー表示
   (ループへ入る前に人間へ通知)。

---

## 4. Source Package(ZNAS v2)

envelope とセクション機構は v1 の設計を継承し、セクションを再編する。
**v1 との互換は持たない**(v1 reader は書かない・既存 .znasset は破棄可)。コンテンツは
元ソース(FBX/テクスチャ/エディタ再保存)から v2 として再 import する — 現在の規模
(Sandbox+Sponza)なら数時間で、migration 基盤を書くより安い。
なお「未知フィールド保持」「CustomVersions」は v1 互換のためではなく
**v2 以降の前方互換**(将来のスキーマ進化)のための機構であり、初版から入れる。

```
[エンベロープ]  v1 同等 + formatVersion=2
[SectionDir]    v1 同等(セクション追加は今後も非破壊)
[ImportMap]     { AssetId(16B), expectedTypeId(u32), kind(u8=RefKind), pad(3B) } × n
                … v1 の Imports/SoftRefs を統合・置換
[ExportMap]     { subId(u32), typeId(u32), outerSubId(u32), flags(u32), dataOffset(u64), dataSize(u64) } × n
                … パッケージ内オブジェクト表。単一オブジェクト型は 1 行(subId=0)。
                **設計判断**: UObject 級の任意ネスト/巡回グラフ/export 単位遅延ロードは非目標
                (複雑な振る舞い付きオブジェクトは C# スクリプト+schema 出力で表現する賭け)。
                ただし表形式自体は一般形なので、必要になれば per-export 遅延ロードは
                dataOffset/Size を使って**フォーマット変更なしで後付けできる**(escape hatch)
[RegistryMeta]  FieldId タグ付き KV … 名前・タグ・型別ブラウズ情報・依存サマリ。
                **エディタ/依存解析はこのセクションと ImportMap だけで完結する**(payload を開かない)
[CustomVersions]{ systemId(u32), version(u32) } × n … サブシステム別 migration 判定(UE FCustomVersion 相当)
[Debug]         FieldId→名前の対応表を含む(診断用。wire の意味には関与しない)
[Thumbnail]     v1 同等
[Payload]       FieldId タグ付き codec(下記)。ExportMap の dataOffset が各オブジェクトの開始を指す
[bulk...]       v1 同等(InlineOffset / ContentHash)
```

### Payload codec(source)

```
record  := field*
field   := [fieldId: varint] [wireType: u8] [payload]
wireType: Fixed32 | Fixed64 | VarInt | Bytes(len 前置) | Struct(len 前置・入れ子 record)
          | Array(len 前置・要素 wireType + count) | ObjectRef | LocalRef(subId)
```

- 未知 fieldId は **skip かつ保持**(古いエディタが新しいアセットを開いても未知フィールドを落とさず再保存)。
- optional 追加は migration 不要。既定値は省略可。
- map/set はキー順、field は FieldId 昇順で直列化(**決定性**: 同一入力 → 同一バイト列。
  payloadHash が意味を持つ前提)。
- 外部参照は ObjectRef(ImportMap 行を指す index でも可だが、wire は AssetId+SubId の値そのもの
  とする — セクション再編で index がずれる事故を構造的に排除)。
- パッケージ内参照は LocalRef(subId)。内部循環は ExportMap の 2 相復元(生成→リンク)で解決。
  外部 Hard 循環は cook 時にエラー。

---

## 5. Product Package(cooked)

**コンテナは同じ ZNAS envelope を流用**し(IO/セクション機構の二重実装を避ける)、
`flags` に Product ビット、schemaVersion スロットに **ProductVersion** を入れる。

```
[ImportMap]     flatten 済み直接依存(EditorOnly 除去済み・Hard/Soft/Streaming のみ)
[RegistryMeta]  ランタイム診断用の最小情報
[Payload]       relocatable blob(下記)
[bulk...]       residency 単位に分割したチャンク:
                texture mip 群 / meshlet page / DXIL / パラメータブロック …
                (将来の streaming・CPU bulk 解放の単位。ChunkId=ContentHash 化は枠のみ)
```

### Payload(product blob)規約 — [Hagen] の frozen pointer 設計を採用

参照の wire 表現(SmSchema の「所有 × 局所性」を Zen 向けに縮約):

```
FrozenLocal   : RelPtr32{ 相対 offset }          … 同一 blob 内の内部参照(自己完結)
FrozenImport  : u32{ ImportMap 行 index }        … 外部アセット参照(値の GUID を payload に埋めない)
RelSpan       : { offset: u32, count: u32 }      … 配列
StringRef     : { offset: u32, len: u32 }
ChunkIndex    : u32{ BulkIndex 行 index }        … bulk チャンク参照
```

- **source と product で参照の符号化を意図的に変える**: source payload は AssetId+SubId の**値**
  (セクション再編で index がずれる事故を排除=堅牢性優先)、product は ImportMap **index**
  (blob はアトミック再生成されるので index ずれが構造的に無い=密度と速度優先)。
- ロード = blob を arena へ 1 回展開(無圧縮なら mmap そのまま)+ base 相対で view を開く。
  **フィールド単位の reflection decode・ヒープ確保・「unfreeze」パスをしない**(SmSchema の
  alive/frozen 二状態のうち frozen 読みのみを採る — ポインタ書き換えパスを持たない方が単純で、
  Zen の view 規約なら不要)。
- 先頭に validation ヘッダ(ProductVersion / サイズ / 範囲チェック)。`View::Open` が検証して失敗を返す。
- **セクション = 「割当先・strip・residency」の単位**([Hagen] の section→allocator 対応の一般化):
  Payload(常駐 CPU)/ bulk 各チャンク(residency 単位: mip 群・meshlet page・DXIL)/
  Debug(shipping strip)。offset は u32 に制限(1 セクション ≤ 4GB。SmSchema と同じ実用限界)。
- Texture ピクセル・頂点・meshlet 等の大物は blob に埋めず bulk チャンク参照(現行方針の継続)。
- migration は product には**存在しない**: ProductVersion 不一致 = 再 cook(source から再生成可能の原則)。
- 生成: 型ごとに Product Writer(C#/cook 側)と Product View(C++/runtime 側)を schema から生成。
  現行の手書き SerializeRuntime/DeserializeRuntime を型ごとに段階置換する。

### 機械的 cook を既定にする(source ≈ product 収束・[Hagen])

SmSchema の到達点は「source と runtime data はほぼ同じもので、変換は
**①フォーマット再符号化 ②ランタイム向け再配置 ③フィールド/セクションの strip** に縮退する」。
Zen もこれを既定にする: schema から **generic cooker(recode + rearrange + strip)を自動生成**し、
カスタム cooker は「真に派生するもの」(テクスチャ圧縮・meshlet 化・DXIL・凸包)だけに限定する。
DataTable・設定・レベル/Prefab 構造など大半の型は generic cooker で済み、cooker の実装数と
stale リスク(P7)が同時に減る。

---

## 6. Build Plane(cook パイプライン)

### 依存の 3 分類(O3DE 型)

```
SourceDependency  … 出力に内容が焼き込まれるソース(nested prefab、slang include、…)
                    → BuildKey に full hash が混ざる。変更 = 再 cook
JobDependency     … 先に cook が終わっている必要がある他ジョブ(shader → material)
                    → スケジューリング制約。
ProductDependency … cooked が実行時にロードする参照(material → texture)
                    → product の ImportMap へ。変更されても再 cook 不要
```

### 依存の 2 軸(Include / Reference)と「cook = Reference 射影」(決定・2026-08-02)

上の 3 分類のうち Source/Product は、直交する 2 軸として読み直せる(Capcom の
Include/Reference と同じ区別。UE/Unity は Reference 一本のモデルに後からこの軸を
補修しており、cook を第一級に持つ設計では初日から分けるのが正しい):

- **Include 軸**: このアセットの cook は、あのアセットの**内容**に依存するか。
  変わったら再 cook(= SourceDependency)。記録は宣言ではなく**事実**から:
  cooker が `OpenDependencySource` / `OpenSource` で読んだ瞬間に自動記録される。
- **Reference 軸**: このアセットの実行は、あのリソースの**存在**に依存するか。
  ロード時閉包(= ProductDependency = product の ImportMap)。宣言は**型**から:
  `[ZnProperty]` な `AssetId` / `AssetId<T>` フィールドを Dependency Visitor が拾う。

直交なので 4 象限が全部実在する:

| | Reference あり | Reference なし |
|---|---|---|
| **Include あり** | メッシュ→マテリアル(内容を読んで slot remap し、かつランタイム参照)/ マテリアルインスタンス→**根**(レイアウトを読み、ランタイムは根に結び付く。2026-10-03 に右の象限から移動 = MaterialInstance.md) | マテリアルインスタンス→**中間の親**(上書きを畳み、ランタイムは見ない) |
| **Include なし** | マテリアル→テクスチャ(Guid を焼くだけ) | EditorOnly(サムネイル等) |

**cook は依存グラフの Reference 軸への射影である**: source の ImportMap は全エッジの
完全な記録(参照ビューア・削除ガード・リネーム追跡が見る)、product の ImportMap は
ランタイムローダへの指示書(Reference エッジのみ)。C/C++ で言えば source は
`.cpp + #include`、product は `.exe + DLL インポートテーブル` — include したヘッダが
exe のインポート表に載らないのと同じ理屈で、焼き込んだ親は product に載らない。

実装規則(AssetCookDriver の封筒合流):

1. source ImportMap の product への合流時、**EditorOnly に加えて
   `ConsumedSourceIds`(cooker が OpenDependencySource で消費した Id)を除外**する。
   Include 専用エッジが Hard としてランタイム閉包へ漏れる(親 product+その閉包が
   推移的に常駐する)ことを構造的に防ぐ。
2. **Include かつ Reference** のエッジ(内容も読み、実体もランタイム参照する)は、
   cooker が product の ImportMap へ**明示的に書く**。cooker の行は合流より常に優先
   されるので、差し引きの影響を受けない。内容を読んだ cooker は参照の存在を確実に
   知っている — 合流はあくまで「cooker が扱わなかった参照の穴埋め」である。
3. フィールド型による軸の宣言(`BuildRef<T>` 等)は**導入しない**。ユーザー向けの
   参照概念は `AssetId<T>` の 1 つに保ち、Include 軸は cooker の挙動という事実から
   導出する。cook 前に静的な Include グラフが要る需要(Build Plane のスケジューリング)
   が実際に来た時点で再検討する。

### BuildKey(P6/P7/P8 の根治)

```
BuildKey = Hash(
    containerFormatVersion,
    型の SchemaVersion + CustomVersions,
    builderId + CacheStamp(ツールバイナリ内容ハッシュ),
    正規化した cook settings(reflection で決定的に直列化),
    PlatformProfile,
    source の contentHash,
    Σ SourceDependency の full hash )
```

- **依存は自動記録**: cooker はファイルを直接開かず `CookContext.OpenSource(path)` /
  `OpenDependency(assetId)` 経由で読む。開いた瞬間に SourceDependency として記録され、
  BuildKey とマニフェストへ自動で入る。`BakedSources()` の手動申告は廃止(P7)。
- Material の shader 依存は OpenSource が slang include 解決を通ることで**実依存だけ**になる(P8)。

### ソース内容ハッシュの埋め込み(SourceContentHash・設計・実装 2026-10-03)

**動機(実測)**: `BuildStaticKey` の `src:` は解決のたびにソース .znasset の**全バイト**をハッシュしている。Bistro の
`zen bench level-open` で 1 回あたり **49.6 GB**(cold・warm とも同じ。依存 `dep` は 2.5 MB、product 27 MB、CAS 31 MB)=
ハッシュのほぼ全部が `src`(EditorPerfMeasurement.md §8)。同じテクスチャが数千回解決され、毎回数 MB〜数十 MB を読む。

**決定**: ソースの内容ハッシュは**書いた人が書いたときに 1 回だけ計算して封筒に入れる**。cook の鍵を作る側は封筒の
数十バイトを読むだけにする。ハッシュはファイルと一緒に VCS を移動するので、clone 直後・別マシン・将来の共有段でも
計算し直さない(手元の (サイズ, 更新時刻) 表で再計算を省く方式は、表が手元にしか無いので clone 直後に全計算になる)。

1. **定義(SourceContentHash v1)** = xxHash128(`AssetHash` と同じアルゴ)を、次の正準列に順に流したもの:
   - **封筒の値(formatVersion / flags / assetGuid / assetTypeId / schemaVersion)はハッシュに入れない**。これらは鍵を作るときに
     封筒から**その場で読んで**鍵へ直接入れる(下の 4)。封筒はどうせ読むので費用は増えない。理由: 書いた後に封筒を
     直接書き換える経路(`PatchAssetId`。旧ツールのものは印を消さない)があっても、記録したハッシュが嘘にならない。
   - SectionDir の順に、**Thumbnail 以外の各セクション**の `tag(u32) + 長さ(u64) + 本体`。BulkIndex の行は InlineOffset の
     `offset` を 0 にして流す(サムネイルの大きさでずれるため。CAS 行の内容ハッシュはそのまま入る)
   - InlineOffset の bulk 本体を BulkIndex の順に `長さ(u64) + 本体`
   - **Thumbnail だけを外す**: cook の結果に効かない唯一のセクション。サムネイルの後書きで再 cook しない(今はファイル全体の
     ハッシュなので再 cook される)。Debug(EditorMetadata)は外さない — 取り込み記録などを読む cooker/焼き込みがあり
     (例: PlacementBakeRunner)、「効かない」と言い切れないため。
     **前提**: ソースの Thumbnail を product へ運ぶ cook が無いこと。旧形式の Skeleton/AnimClip をそのまま写す互換 cook
     (`LegacyProductPassthrough`。ソース全体をコピーして assetGuid だけ書き換える)は Thumbnail ごと写すので、
     写すときに Thumbnail を外す(同じ鍵 → 同じ product を守る。product にサムネイルは要らない)。
2. **置き場**: 封筒の `payloadHash` 欄(offset 72..104、32 B)。`[0..16)` = ハッシュ(XXH3-128 の**正準形 = ビッグエンディアン
   16 B**。C++ `XXH128_canonicalFromHash` と C# `XxHash128` の出力が一致することは CAS の名前で既に使っている)、`[16]` = 種別
   (1 = SourceContentHash v1)、残りは 0。今この欄を値として使っている所は無い(C# は書かず、C++ は 0 を書く。読むのは
   コンテンツブラウザの表示だけ)。product にも同じ定義で入れる(害が無く、書き手を分けずに済む)。
   - **有効の印 = 封筒の reserved 欄(offset 108、u32)に `'ZSH1'`**。印が無ければ値があっても**未記録**として扱う。
     理由: 旧ツールの C# writer は読んだ `payloadHash` をそのまま書き戻す(AssetFile.cs の ReadScalars → Write)ので、
     旧ツールで中身を変えると古い値が残る。一方 reserved は旧 writer が常に 0 を書く(C#・C++ とも)ので、旧ツールが
     一度でも書いたファイルは印が消えて自動で未記録に落ちる。reserved はどちらの reader も検査していない(読み捨て)。
3. **書き手は呼び手の値を信じない**: C# の `AssetFile.Write` / `ToBytes*` / `RebuildWithHeader` は、ヘッダを書く前に
   必ず自分で計算して入れる(呼び手が設定し忘れる経路を作らない)。参照置換(`AssetReferenceReplacer`)、EditorMetadata の
   差し替え、cook ドライバの封筒転写は `RebuildWithHeader` を通るので自動で正しくなる。
   - 書いた後にバイト列を書き換える `PatchAssetId` は assetGuid だけを変える。assetGuid はハッシュに入らず鍵へ直接入るので、
     計算し直しは要らない(新旧どちらの `PatchAssetId` でも正しい)。封筒をその場で書き換える経路はこれだけ(実装時に再確認)。
   - `Write(Stream, …)` の後ろへ呼び手が inline bulk を足す使い方はハッシュから漏れる。inline bulk の行を持つヘッダで
     `Write` を直接呼んだら例外にする(inline bulk は `ToBytes(…, bulk)` 系だけが書く)。
   - C++ の `SaveAssetFile` / `SaveAssetFileWithChunkRefs` も同じ定義で計算する(xxHash は同梱済み)。C# と C++ の
     値が一致することを golden テストで固定する(同じヘッダ+payload+bulk → 同じ 16 B)。
4. **読み手**: `BuildStaticKey` の `src:` は SourceContentHash にする(接頭辞を `src2:` に変え、旧鍵と混ざらないようにする)。
   - 印 `'ZSH1'` と種別 1 の値があれば、**それを読むだけ**(ファイルの残りは読まない)。ただし信じる前に
     **構造の検査**をする: 封筒の読み取り(各セクションがファイル内に収まる)に加えて、BulkIndex の InlineOffset の範囲が
     ファイル内に収まること(今の `TryReadHeader` は inline bulk の範囲を見ず、`BulkChunksResolvable` も inline を飛ばす)。
     今はファイル全体のハッシュが変わるので末尾の切断も再 cook → cooker の失敗で表に出るが、埋め込み値ではそれが起きない。
     サイズの比較だけなので安い。**同じ長さのまま中身が壊れたもの**は検出しない(検査コマンドの担当。下の 5)。
   - 未記録(印が無い)なら、同じ関数でファイルからその場で計算する。**同じバイト列なら、計算した値と後で記録した値は同じ**
     なので、ハッシュ欄だけを書き足す移行(下の 6)では鍵は変わらない。鍵の `src2:` 部 = 封筒の値(その場で読む)+
     SourceContentHash。未記録で計算した回数は計測カウンタに数える
     (`hash.bytes[purpose=src]` に加えて未記録の件数)。
   - ZNAS でないソースは従来どおりファイル全体をハッシュする(接頭辞を分ける)。
   - 依存(`CookDependency.Observe`)も、相手が ZNAS なら**同じ値**(封筒の値+SourceContentHash。記録済みなら読むだけ)を使う。
     速さのためではなく(実測 2.5 MB)、鍵の意味を揃えるため: ファイル全体のハッシュのままだと、親マテリアルのサムネイル
     差し替えや下の 6 の移行(ハッシュ欄の書き足し)で、内容が同じでも子(MaterialInstance 等)が再 cook される。
     ZNAS でない依存(.slang など)は従来どおりファイル全体。**記録する側も同じ関数**を通す: `Observe`(パスから観測)と
     `TryOpenSource`(cooker が読んだバイト列から記録)は、1 つの「依存の識別値」関数(ファイル用・バイト列用の 2 入口)を使う。
     片方だけ変えると記録と照合が食い違い、毎回 stale になる。
5. **信頼の範囲と嘘の検出**: 埋め込みの値は「書き手の申告」。書き出し API を通らずに中身が変わると(手での書き換え・
   壊れたコピー・API を通さないツール)、古い cook 結果が**黙って**使われる。対策:
   - 書き出し口を上の C# 3 系統 + C++ 2 関数に限る。`.znasset` を `File.Write*` で直接組み立てる経路が無いことを
     実装時に洗い出して確かめる(バイト列は必ず上の口で作る)。
   - 検査コマンド `zen assets verify-hashes [--fix]`: 全ソースを計算し直して封筒の値と比べ、食い違い・未記録を一覧にする
     (`--fix` は下の 6 と同じくハッシュ欄と印だけを書き直す)。毎回の読み込みでは検査しない。
   - 途中で切れたファイルは、上の 4 の構造の検査で未記録と同じく扱わず**失敗**にする(古い cook 結果を返さない)。
   - ロック型のバイナリ VCS(§12)なので、マージで中身と値が食い違うことは起きない。
6. **移行**: 鍵の接頭辞が変わるので、既存の cook 結果は 1 回だけすべて作り直しになる。未記録のままでも正しく動く(遅いだけ)。
   記録は `zen assets verify-hashes --fix` で一括で入れる: **ハッシュ欄(72..104)と印(108)だけ**を書き換えた写しを temp に作って
   atomic に置き換える。中身のバイト列は変えないので、native opaque のアセットにも使え、そのアセット自身の鍵も、
   それを依存として記録した側の鍵も変わらない(依存も同じ値で観測するため。上の 4)。
   `resave-assets` は移行に使わない(再シリアライズでバイト列が変わる = 例: 無名 bulk に BulkNames が付く → 鍵が変わり再 cook。
   また opaque を飛ばす)。再保存した結果に新しい writer が値を入れるのは正しい動作(中身が変わったので)。
7. **変えないもの**: 下の「実行規律」7 の残課題(鍵を作った後に cooker がファイルを読み直す窓)は、この変更で悪くも
   良くもならない(今も `src:` を計算した後に cooker が読み直している)。
8. **テスト(わざと壊すと落ちること)**: C#/C++ の同一入力 → 同一 16 B(golden)/ Thumbnail だけの変更で値が不変、
   それ以外(payload・inline bulk・CAS 行・imports・EditorMetadata)の変更で値が変わる / 旧 `PatchAssetId` 相当(封筒の
   assetGuid だけを書き換え、印もハッシュも残す)で**鍵が変わる** / 依存の親に `--fix` をかけても子の鍵が変わらない / `PatchAssetId` 後も
   記録値 = 計算値 / 旧 writer 相当(印を 0 に戻す)で未記録に落ちる / inline bulk の末尾切断で鍵の取得が失敗する
   (メモリ・ディスク・派生キャッシュの各経路)/ `verify-hashes --fix` の前後で鍵が同じ・中身のバイト列が同じ /
   inline bulk の行を持つヘッダで `Write` を直接呼ぶと例外。

### 実行規律(P5/P10)— 唯一の手順 = `CookService`(Core・2026-09-27 実装)

エディタの cook-on-resolve(AssetPathResolver)と CLI(cook / closure)は **同じ `CookService.EnsureCooked`** を呼ぶ。
片方だけ temp を使わない・片方だけ検証が薄い、という差は構造的に存在しない(監査 2026-09-27 の設計指摘 3)。

1. **排他は出力ファイル単位・プロセス横断**(名前付き Mutex)。エディタと CLI が同じ Intermediate/Cooked を共有しても
   同じ出力へ同時に書かない。エディタ内の per-AssetId ロックと循環ガード(同一スレッド再入 = エラー)はその上に重なる。
2. **鮮度 = 記録・product・入力の三者一致**: 記録(.cookmanifest)の staticKey 一致 ∧ 依存の状態/ハッシュ一致 ∧
   **記録の ProductHash とディスクの product が一致** ∧ 封筒可読 ∧ bulk 解決可。「ファイルがある」ことを正しさの根拠に
   しない(product だけ別世代 = CLI の上書き・途中終了・破損 = stale。設計指摘 2)。エディタのメモリ項目は公開時の
   product のサイズ+更新時刻を持ち、差し替えを検知したら記録との照合へ落とす。
3. **復元は検証してから公開**: 派生キャッシュの実体は temp へ取り出し、内容ハッシュ・封筒・identity・bulk を確認した
   後に atomic rename。壊れた実体は削除して「無いもの」として扱う(壊れた項目が旧成果物を壊すことはない)。
4. **cooker は temp へ書く** → 検証(封筒・identity・bulk)→ product を atomic rename → 記録を atomic 保存 →
   記録と実体を派生キャッシュへ。記録が product を指す(ProductHash)ので、記録の保存前に止まっても次回の照会が
   不整合として stale にする。
5. **CAS の完全性は境界で見る**: 取り込み(Store)は同名 blob のサイズ違いを破損として置き換え、復元は内容ハッシュを
   再検証する。毎読み取りの全検証はしない。
6. Material の CacheStamp はプロセス寿命で固定しない(シェーダソース+コンパイラの stat 署名が変わったら内容ハッシュを
   取り直す = エディタ常駐中の .slang 編集で再 cook される)。**再 cook の判定と中間生成物(DXIL)キャッシュの再利用判定は別**
   (UE の cook dependency と DDC key の関係と同じ): MaterialBake のシェーダキャッシュは L1(メモリ)/L2(ディスク)とも
   キーに CacheStamp を含める = Include 依存(シェーダ)の変更が中間キャッシュまで届く。片方だけでは旧 DXIL が焼かれる。
   **規約**: cooker 内部の中間キャッシュの鍵には、**その中間生成物に影響する入力・依存・設定・ツール実装の識別情報を
   すべて**含める。外側の再 cook 判定(BuildKey)だけに依存しない。CacheStamp を含めるだけでは不十分 — 例えば設定アセット B の
   値から中間データを作る cooker は、B の現在値も鍵に入れないと「B 変更 → 再 cook → 中間キャッシュが旧結果」が再発する。
   Material では生成ソース(グラフ由来)+ エントリ + stamp(シェーダ群+コンパイラ)がその全部に当たる。P8 で依存追跡を
   細かくしてもこの条件は維持する。
7. **既知の残課題(設計指摘 1)**: 記録する入力と cooker が消費する入力は同一バイト列とは限らない(`src:` はハッシュ後に
   cooker が読み直す・OpenDependencySource はパスを返す)。cook 中の同一ファイル編集で「別の内容から作った成果物が
   正しい鍵で永続化される」窓が残る。TryOpenSource(読んだバイト列をハッシュ)が先例で、主ソースと依存も「読んだ
   バイト列を渡す」形へ寄せるのが解。共有段を開く前に閉じる。

### 派生キャッシュ(記録 / 実体 / 共有段の 3 層・決定 2026-09-27)

決定性(原則 7)+ BuildKey が揃うと、cooked は**内容アドレス可能**になる。構造は
UE Zen Server・Guerrilla GlobalStore・SOL-AVES(Phoenix Cache)が独立に到達した同じ三層に揃える:

```
記録(KVS) : StaticKey(primary) → 候補 ArtefactRecord[]
              ArtefactRecord = { 依存の種類+状態+ハッシュ(auxiliary), 結果種別,
                                 product ContentHash, ログ ContentHash, priority }
実体(CAS) : ContentHash → bytes(product 本体・bulk チャンク・cook ログ。すべて不変)
表(Manifest): AssetId → product ContentHash(ランタイム/スタンドアロン向け。§7)
```

- 照会は「StaticKey で候補を引く → 各候補の auxiliary(記録した依存の現在値)を照合 →
  一致した候補の ContentHash で CAS から実体化」。**現状の「前回マニフェスト 1 候補」方式を
  N 候補へ一般化**したもの(ブランチの行き来・include 集合の揺れでヒットする)。
- **不在も入力**: 依存エントリは `種類(パス / AssetId) × 状態(Present(hash) / Missing)` を持つ。
  照合時のみ `Unknown`(アクセス拒否等で観測できず)があり、Unknown は再利用不可かつ
  Missing として保存しない。BuildKey は種類と状態を含めて一意に符号化する。
- **失敗も記録**: 決定的失敗(構文エラー等)は依存照合付きで記録(priority 0)。未解決参照は
  参照が現れたら無効化(Missing の記録で自動)。タイムアウト/キャンセル/一時 I/O は記録しない。
- **GC は到達可能性**: 保持する記録 → product → bulk → ログ を mark し、未到達の実体を sweep。
  記録の期限切れは記録側の保持方針だけに適用し、実体を時刻で消さない(SOL-AVES が数か月の
  改修で学んだ教訓)。公開順序は「実体を保存 → 揃ったことを確認 → 記録を原子的に公開」。
  GC は cook が走っていない明示操作(単一書き手)として実装し、リースや猶予窓は並行化が
  要求するまで持たない。pin(この版を保持する約束)は記録の保持方針であって物理ストアの分離
  ではなく、バックアップの代わりにもならない。

#### 共有段(決定・2026-09-27: 非目標から目標へ)

AAA 規模の実運用(SOL-AVES: 27.5h → 8min、UE DDC、Guerrilla GS)は共有段が本体であり、
**後付け可能な形にするだけでなく実装する**。ただし実装順は「ローカル 3 層 → 共有段」で、
共有段は**ローカルだけで実装確認できる**ことを要件にする。

```
L1 メモリ            (プロセス内。既存 _cooked)
L2 ローカルディスク   Intermediate/DerivedCache(記録)+ Cooked/cas(実体)
L3 共有              ICacheStore 経由。read-through / write-through
```

- **ICacheStore(記録と実体の 2 面)**: `FindRecords(primaryKey)` / `PutRecord` /
  `HasBlob(hash)` / `GetBlob` / `PutBlob`。バックエンドは差し替え可能:
  1. **DirectoryCacheStore**(最初に実装): 任意のディレクトリ(ローカル・NAS・共有フォルダ)を
     共有段として使う。**ローカル検証はこれで行う**: 同一マシンで別 Intermediate を持つ 2 つの
     ワークスペースが同じディレクトリを指し、A で cook → B は cook せずヒット、を
     単体テストと CLI(`zen cook --shared-cache <dir>`)の両方で固定する。
  2. HTTP ストア(後段): 講演の Phoenix Cache / UE Zen Server 相当。DirectoryCacheStore と
     同じテストを通すことを合格条件にする。
- **鍵の機械横断性が前提**: StaticKey は既に内容ハッシュのみ(絶対パス無し)だが、
  **依存エントリの Path は現状 `Path.GetFullPath` の絶対パス**で、これが BuildKey に入る
  = 機械ごとに別鍵になる。依存エントリ拡張(上記)の時点でパスを**マウント相対の仮想パス**
  (IContentMount のルート名 + 相対)へ変え、エンジンルート配下(ZnShaders 等)は
  `engine:` 接頭で表す。これを守るテスト:「ワークスペースを別ドライブへ複製しても
  BuildKey が同一」。
- **遅延取得**: 記録がヒットしたら ContentHash だけを L2 の記録へ写し、実体は resolve が
  要求した時に L3 から取る(SOL-AVES の「ビルド完了(仮)」)。ランタイム Manifest(§7)が
  ContentHash で参照する設計なので追加の機構は不要。
- **信頼境界**: 共有段の実体は「ハッシュが一致する」ことしか保証しない。書き手の認証と
  記録の出どころ(署名付き manifest 等)は HTTP ストア導入時に決める。ハッシュ関数は
  現状 xxHash128(AssetHash.Version=1)。信頼できない相手と共有する段階で BLAKE3 へ
  切り替える(Version を上げれば全鍵が無効化される設計。両言語同時切替+golden 必須)。
- **CI との接続**: CI の cook が L3 へ write-through するだけで、開発機のコンパイラ実行は
  「CI が見ていない変更分」に限られる(講演の運用形)。
- 依存の鮮度判定はファイル stat/ハッシュ再計算ではなく**索引(§8)を引く**
  ([Marcelis]: 400 万ファイル規模では依存チェックが索引参照になっていることが cook 速度の
  本体)。当面は現行の hash 照合で可・索引導入時に切替。

#### 実装順(2026-09-27 合意)

1. **実装済(2026-09-27)** 照合ロジックの一本化 — `CookManifest.DependenciesStillMatch(entries, locator)`
   (Core)を App の cook-on-resolve と CLI の closure が共用。App 側の複製は削除。
2. **実装済(2026-09-27)** 依存エントリ拡張 — `CookDependency.cs`(Kind Path/Asset × State
   Present/Missing、照合時のみ Unknown)+ `CookDependencyLocator`(鍵 = `/Game/…` → `project:/…` →
   `engine:/…` → `abs:` の順。Observe は FileNotFound/DirectoryNotFound だけを Missing、拒否/その他
   I/O は Unknown。File.Exists は権限エラーを false に潰すので使わない)。`AssetCookContext.TryOpenSource` /
   `OpenSource` / `OpenDependencySource` が不在を記録し、観測失敗は記録せず例外(ドライバが in-process
   例外を失敗結果へ畳む=マニフェストも派生キャッシュ記録も書かれない)。manifest FormatVersion=2
   (v1 は TryLoad が null = stale)。BuildKey は `kind␟key␟state␟hash` を LF 区切りで符号化。
   テスト: CookDependencyTests(7)+ AssetPathResolverTests(不在→出現→消失→派生キャッシュ復元 /
   再起動跨ぎ / Unknown は記録を壊さず解消後に再利用 / ワークスペース複製で BuildKey 同一かつ
   派生キャッシュ命中)。ZenEditor.Tests 1515/1515 緑。
   **副作用**: 既存の .cookmanifest は全て v1 = 次回 resolve/closure で全 cooked が再 cook される(1 回きり)。
3. **記録/実体分離+共通手順 実装済(2026-09-27)**: `CookService`(照会→派生キャッシュ→temp cook→検証→公開→記録)を
   App/CLI が共用。DerivedCache は記録(`<xx>/<BuildKey>.cookmanifest`)だけを持ち、実体は Cooked/cas の
   `<ProductHash>.bin`(bulk と同じストア)。復元は検証後に公開。CAS の取り込み境界で完全性(サイズ)を見る。
   旧形式(`<key>.bin` コピー)は到達不能=削除して可。**残**: 到達可能性 GC(明示操作)・設計指摘 1(消費バイト列の記録)。
4. N 候補照合 + 失敗記録(結果種別を AssetCookResult に追加)+ cook ログを実体として保存。
5. ランタイム Manifest(AssetId → ContentHash)を cook closure が出力。`--level` は manifest 1 つで起動。
6. ICacheStore + DirectoryCacheStore(共有段のローカル検証)。
7. HTTP ストア・認証・BLAKE3 切替(共有相手が信頼境界の外に出る時)。

---

## 7. Runtime Plane(ロード・寿命・residency)

> API 仕様とワークフローの詳細は **`AssetSystemV2_RuntimeAPI.md`**(コンパニオン文書)。

### 状態機械(P2 の根治)

```
Known → MetadataReady → PayloadReady → ReadyWithHardDeps → (GpuReady)
                                   ↘ FailedSelf / FailedDependency
Reloading(hot reload 中。旧世代は参照者が生かす)
```

- `ResourceLoadRequest` に **LoadPolicy** を追加:
  `Self`(現行互換)/ `WithHardDependencies`(Hard 閉包の合流。既定へ移行)。
- 合流は product ImportMap(flatten 済み)を fan-out して join。失敗は FailedDependency として伝播。
- Soft は合流しない。Streaming は residency manager(将来)の要求駆動。

### CPU residency の分離(P9 の根治)

```
恒久生存 : identity(Guid)・product ヘッダ・ImportMap・ChunkRef 群(数百 B)
解放可能 : CPU bulk(ピクセル・頂点)— GPU upload 完了後に Evict 可。
           再必要時(device loss / 再 upload / CPU 読み)は ChunkRef から再ロード
GPU 実体 : ブリッジキャッシュ(現行)。retire/遅延破棄も現行
```

- `TResourcePtr` の意味は不変(identity と世代を掴む)。bulk は Res* 内で
  「常駐 or ChunkRef のみ」の二状態を持つ。texture/mesh streaming はこの二状態の一般化として実装する。

### Hot reload(現行機構の形式化)

新世代を一時領域に生成 → 検証 → CPU decode → GPU upload → **フレーム境界で世代 swap**
(binder の単一入口 = 現行 OnAssetPathRegistered)→ 旧世代は GPU fence 後に retire。
新世代の生成に失敗したら旧世代を維持(atomic publish が前提を与える)。

### 解決権限の一元化(document store の Zen 形・[Hagen])

SmSchema が「外部ポインタを誰が解決するのか(Foo か Bar か)」に答えるため document store
(解決ポリシーを持つ裁定者)へ至ったのと同じ問いに、Zen はこう答える:
**ResourceManager が唯一の document store であり、LoadPolicy が解決ポリシーである。**
個々の Res*/View は外部参照を自力で解決しない(ImportMap の index を持つだけ)。
hot reload の世代 swap・依存閉包の合流・Evict/再取得は全て ResourceManager のトランザクションとして
実行される。この一元化により「片方だけ unfreeze された参照」という状態クラスを型的に排除する。

---

## 8. Editor Plane(索引・[Marcelis] の Asset Indexer を実装指針に)

- **Asset Index** = 全アセットの RegistryMeta + ImportMap + cook マニフェストの集約(派生物=再構築可能)。
- **索引するのは Type / GUID(+SubId)/ Name / Links(参照)だけ**。プロパティ全量は索引しない
  (Guerrilla も lighting type や compression settings は索引外 — RegistryMeta の型別拡張は
  ブラウズ表示用の少数に留める)。ファイル表とオブジェクト表の 2 層。
- Content Browser・依存グラフ・逆参照・検索・validation(dangling 参照検出)は**索引だけ**を読む。
  payload を開くのは編集時のみ(P11 の根治)。「レベル俯瞰マップをファイルを開かず描く」が到達基準。
- 更新はエディタの import/save/cook イベント駆動 + **USN Journal による差分検出**
  (フルスキャンは初回と修復時のみ)。
- 実装規模の参考値([Marcelis] 実測): 400 万ファイルで クエリ 2.5 分(直読み)→ 16ms(索引)、
  データ 2TB → 5GB。技法: 文字列プール(dir/name/ext 分離)+ 列ごとのビットパック
  (拡張子 2 bit・ファイル名 15 bit 等の実測エントロピー幅)+ mmap スナップショット + バッチ/MT。
  Zen は当面 SQLite で始めてよいが、**スキーマ(2 層+Links)と更新経路(イベント+USN)は
  最初からこの形**にする — Guerrilla の旧 SQLite が 25 秒で頭打ちになったのは実装でなく
  「毎回ファイルを見に行く更新経路」が原因のため。

---

## 9. 非目標(明示)

- **VFS(ProjFS 等の仮想ファイルシステム)/ Detours 型 I/O フック** — Zen の cooker は
  in-process で OpenSource を通すため不要。**共有 KV ストアは 2026-09-27 に非目標から
  目標へ移した(§6 共有段)** — ローカルで検証可能な DirectoryCacheStore から始める。
- **pack/チャンクコンテナ(IoStore 相当)** — 出荷物が存在してから。product が chunk 分割済みなら後付け可能。
- **独自 DDL(.zschema 言語)** — 既存 reflection の生成強化で同じ場所に着く。
- **path の canonical 化 / assets-as-entities / stringly-typed** — 採らない(先行事例の失敗)。
- **分散 cook / per-platform 並列ファーム** — profile 軸だけ設計に入れ、実装は後。

---

## 10. 実装計画(クリーン実装・互換レイヤなし)

**方針**: v1 との互換レイヤ・migration ツールは作らない。新実装を組み、呼び出し側を一括で
載せ替え、旧コードとフォーマットを削除する。コンテンツは元ソースから v2 として再 import。
各マイルストーンは Verify.ps1 + エディタ往復(import→保存→cook→ランタイム表示)で検証する。

```
N0  横断基盤(数日)【完了】
    AtomicPublisher(temp→検証→rename)/ per-AssetId cook 直列化 / 循環ガード —
    v2 Build Plane の部品として新規実装し、現行 cook driver へは最小結線で先行投入
    + **決定性テスト**(同一ソース 2 回 cook → バイト比較。原則 7 の CI ゲート)
N1  Schema Plane(1〜2 週)【完了】
    FieldId マーカー(ZNPROPERTY(Field=N)/[ZField(N)]・必須・生成時検証)
      … 導入したが 2026-10-25 に廃止(#124。名前で識別する。§0 原則 3 の追記)
    + **HeaderTool の schema.json 出力**(TypeId/FieldId/enum/レイアウト。言語境界の単一真実源)
      … Intermediate/Generated/Schema/<Module>.schema.json(write-if-changed・型名ソートで決定的。
        レイアウト offset/align は product 導入の N5 で拡張)
    + C# source generator(schema.json 消費側の骨組み)
      … ZenEditor.SchemaGen(AdditionalFiles 経由・エンジン DLL 非依存)→ ZenEditor.Generated.Cpp
        の enum ミラー生成。schema 欠落は ZENSG001「先に Engine をビルドせよ」
    + 生成 Source Codec(C# writer / C++ reader。**旧 TaggedBinarySerializer の読みは書かない**)
      … C# FieldTaggedSerializer('ZTFS')+ C++ ParseFieldTagged(ZnAsset/FieldTaggedReader。
        commandlet/検証用の最小)
    + Dependency Visitor + golden fixture テスト(C#⇄C++ 往復)
      … AssetDependencyVisitor(型駆動・[ZField] 面。現状 AssetId=Hard、Soft/Streaming 型は N2)
        + golden fixture(FieldTaggedGoldenTests.cs ⇄ FieldTaggedReaderTest.cpp 同一バイト列)
N2  ZNAS v2 envelope【完了】
    ImportMap(RefKind/expectedType)/ ExportMap / RegistryMeta / CustomVersions。
    エディタの保存/寄り import を v2 に切替 → **全コンテンツを元ソースから再 import** →
    v1 reader/writer と旧 .znasset を削除
      … envelope v2 は C#/C++ 両側実装(golden fixture 369B 共有・Product フラグ・Hard fan-out)。
        移行実績: resave-assets で C# 系 198 件 v2 化+reimport-scene(GUID 保存 in-place 再 import
        = ReimportSceneInPlaceAsync。「name N」複製も同一ノード出力から各自の GUID を保存)で
        Sponza メッシュ 1905 件 v2 化・cooked キャッシュ破棄・native ツール v2 再ビルド。
        StanfordBunny(ソース欠落・未参照)は削除。**v1 読みは両側から削除済**(v1 は開けない)。
        payload の ZTBS sniff(AssetSerializer)だけは N5 まで残る。
        backup=Samples/Sandbox/Assets_backup_znas_v1(エディタ実機確認後に破棄)
N3  Runtime Plane(API 文書 §6 の内訳)【完了(AssetId 強型スイープを除く)】
    新 ResourceManager(行状態機械 / Load+LoadPolicy / TryGet / Reload / Evict)
    → binder / EngineLoop / tests / C# interop を一括載せ替え → 旧 API 削除
      … N3a/b: 行状態機械+Load/Prefetch/TryGet/LoadSync/AddProcedural/GetState/Reload/
        AddReadyListener 実装・旧 API 削除・消費側 async 化。
        N3c: TResourceId<T>(Resolve=観測のみ/LoadAsync。ImportMap kind=Soft の C++ 実体)。
        N3d: Resource residency 契約(SupportsBulkEviction/EvictBulk/HasBulkResident/AdoptBulk)+
        EvictCpuBulk/EnsureCpuBulk(ローダ再 decode → 正本へ AdoptBulk=正本/ピン/GPU 不変)。
        ResTexture 対応済(ResStaticMesh と bridge の fence 完了点からの Evict 呼び出しは追って)。
        N3e: interop v3=LoadAsset/GetAssetState + C# AssetRef.LoadAsync()/GetState()+
        AssetState+ZLoadRequest(Update 冒頭ポーリングで OnCompleted 発火)。
        残: AssetId 強型スイープ(§7-4。機械的リネームとして別パス)
N4  Build Plane 完全形【完了(generic cooker は N5 で採用型と同時)】
    CookContext.OpenSource/OpenDependency 自動依存 / BuildKey 完全形 / cook マニフェスト
    / generic cooker(recode/rearrange/strip)/ ローカル派生キャッシュ(BuildKey→ContentHash)
      … AssetCookContext.OpenSource/OpenDependencySource=開いた瞬間に SourceDependency 記録
        (BakedSources 手動申告は削除・PrefabCooker 移行済)。.cookmanifest(staticKey/実依存+
        ハッシュ/productSha256/警告)が鮮度の真実(.cookmeta 置換)。BuildKey=静的部
        (container 版数/SchemaVersion/builderId+CacheStamp/設定/profile/ソース hash)+依存
        ハッシュ列。Intermediate/DerivedCache に BuildKey→成果物+manifest(ヒットで cook
        スキップ=ブランチ切替の再 cook 消滅)。generic cooker は採用型が生まれる N5 で。
        slang include の実依存化(Material)は OpenSource 経由化が要る=残課題
N5  Product blob(型ごと)【Material/Texture/StaticMesh 完了・生成基盤完了】
    Material → Texture → StaticMesh → Prefab。手書き SerializeRuntime を生成 View へ置換・削除
      … 生成基盤: ZNSTRUCT(Product)=POD 宣言がレイアウトの単一真実。HeaderTool が型テキストを
        読み natural-alignment で offset/size/ProductVersion(FNV)を計算 →
        ①generated.cpp に offsetof/sizeof static_assert(コンパイラ検証)
        ②<Module>.products.generated.h に ProductTraits<T>{kVersion,kSize}
        ③schema.json "products"(C# はこの値をそのまま使う=二重計算なし)。
        C# generator が <Type>Writer(ZPRB header+root+tail。span/string 対応)を生成。
        wire: ProductBlobHeader('ZPRB'/version/rootSize/totalSize)+ProductStringRef+
        Vector3f(f32×3 値埋め。**wire 公認 = レイアウト凍結の約束**(SIMD 化・成分順・アライン変更不可)。
        C# writer は x@0/y@4/z@8 決め打ち・使用モジュールの generated.cpp が sizeof/alignof/トリビアル性を
        static_assert 固定)+
        ProductSpan<T>(要素 struct 可・要素内 ProductStringRef 可=offset は blob 先頭基準なので
        要素は固定幅のまま。span を内包する要素は未対応)。
        同モジュール product struct の**値埋めネスト**は HeaderTool が再帰解決(Mesh bounds は
        Vector3f 直埋め済=旧 boundsMinX/Y/Z 散らしは tombstone Field 6..9)。読みは**型付き** ProductView<T>::Open
        =検証(magic/version/rootSize/totalSize/**整列**)+固定オフセット直読み。参照は
        TryResolve/ResolveInto が**破損(nullopt)と正当な空を区別**(要素整列・tail 領域内も検証)。
        payload の所有は ProductStorage(16B 整列・move-only)で、ロード側から Res* へ move する
        (Res*::LoadProduct が AdoptProduct。**blob を保持して view する**=コピー無し)。
        Material 移行済(MaterialProduct+MaterialProductWriter+ResMaterial の ZTBS/v1 読み削除・
        CacheStamp v9=全マテリアル自動再 cook)。golden fixture 104B 両側共有。
        Texture 移行済(TextureProduct+native BuildFlatProductBlob。v1/v2 BinaryWriter 分岐削除)。
        StaticMesh 移行済(MeshProduct+SubMesh/MeshletLod も product 化=GPU 契約が static_assert 保護。
        native ProductBlobBuilder(span/string 対応)。v1〜v3 分岐削除。Sponza 1905 件 GUID 保存で再 import 済)。
        残: Prefab の blob 化(TypeInfo 駆動可変構造=generic cooker 設計と同時。Open Question 6)・
        ZTBS 残面(StructValueTaggedCodec=SceneSync/ComponentRecord・Fbx2Asset material source・
        AssetSerializer sniff)
N6  Asset Index(エディタ)+ 標準ツールセット
    2 層(ファイル/オブジェクト)+ Links・イベント+USN 更新・validation/逆参照/俯瞰マップ。
    cook の依存鮮度判定を索引参照へ切替(§6)。
    索引の上に UE 相当の定番ツールを**索引クエリの UI として**安く実装:
    Reference Viewer(Links の可視化)/ Size Map(索引+manifest の集計)/
    Asset Audit(validation クエリ)/ アセット diff(source dump の text 比較)
```

順序の根拠: N0 は即効の安全網(v2 部品の先行実装なので捨てにならない)。
N1/N2 は「アセット数が少なく壊してよい今」が最安のフォーマット確定。
N3 は N2 と独立に着手可能(現行 Imports を全 Hard とみなして行グラフを先に組める)。
N4 以降は独立で、縦切り(物理シーン)制作と並走できる。

## 11. Open Questions

1. FieldId の付番運用 — 手書き必須(明示)か、初回自動採番+ロックファイルか。**推奨: 明示**(diff で見える)。
2. RegistryMeta の型別拡張をどう生成するか(Asset 型に [RegistryField] を足す想定。
   [Marcelis] に従い**少数に留める**規律をどう守るか)。
3. product の profile 命名(`windows-dx12` を流用するか、品質軸を含めるか)。
4. C++ 側 Source Codec の必要範囲 — ランタイムは product しか読まない設計なら、
   C++ の v2 source reader は commandlet/検証ツール用の最小でよいか。
5. ExportMap 導入時、既存 Prefab の TargetRef と SubId の対応付け(変換規則)。
6. **generic cooker の適用範囲** — recode/rearrange/strip 自動生成をどの型から始めるか。
   Prefab/レベルは entity 展開が「再配置」に収まるか要検証(収まらなければカスタム維持)。
7. **決定性テストの深さ** — 2 回 cook のバイト比較(同一マシン)を M0 で。
   マシン間一致(float 丸め・並列順)まで保証するのはどの型からか
   (テクスチャ圧縮/DXIL はツールチェーン依存があり、ContentHash キャッシュの共有段を
   開くまでは同一マシン一致で足りる)。
8. **product blob の text 表現** — SmSchema は binary/text 両対応を必須にした(diff・triage 用)。
   Zen は product のダンプツール(blob → JSON 出力の読み取り専用)で足りるか、
   双方向 text codec まで要るか。**推奨: ダンプのみ**(product は再生成可能なので)。
```

---

## 12. バージョン管理戦略(決定・2026-07-31)

**決定: ソースアセットはバイナリ(ZNAS)+排他ロック。テキスト+マージは採らない。**
想定 VCS は [Lore](https://github.com/epicgames/lore)(Epic の中央集権 content-addressed VCS。
チャンク化バイナリ+スパースワークスペース+スケーラブルロックが設計中心 = Perforce 文化圏の後継)。

- **なぜマージしないか**: シーンのテキストマージは構文的に通っても意味的に安全でない
  (Unity YAML の実証済み失敗)。コンフリクト解決者がアーティストになる体制では成立しない。
- **diff はテキスト投影(読み取り専用)で提供** — レビュー・変更確認用に ZTFS を
  テキストレンダリングするダンプツール(§11-8 と同方針)。マージには使わない。
- **設計制約(今から守る)**: レベル永続化は**エンティティ/Prefab インスタンス粒度への
  ファイル分解(UE の One File Per Actor 相当)を妨げない**こと。1 ファイル前提を
  フォーマットや API に焼き込まない。ロック運用が AAA 規模で成立するかは
  ロック粒度=ファイル粒度で決まるため、これが本体。
- **エディタ統合は抽象境界(ISourceControlProvider 相当)を挟む** — Lore は pre-1.0 で
  API 不安定なため直結しない。編集開始 checkout / ロック所有者バッジ / 保存時 add・edit
  マークだけ先にインターフェース化し、プロバイダ実装として後付けする。
- cooked product は履歴に入れない(派生物)。共有するなら DDC 相当の別領域。
- コード・config(TOML)は従来どおりテキスト+マージ。

---

## 付録 A: 実装レシピ — Texture を例に「新しいアセット種別を足す」手順

前提: N1〜N5 の基盤が入った定常状態。人が書くのは 5 ファイル(product 宣言 / ResXXX /
XXXAsset / Importer / Cooker)で、頭を使うのは Cooker の変換ロジックのみ。

```
Step 1  C++: product 宣言(TextureProduct.h。ZNSTRUCT(Product)+ZNPROPERTY()。フィールドは名前で識別)
        → Engine ビルド = HeaderTool が schema.json + TextureProductView.generated.h を出力
        (最初にやる理由: C# generator がこの schema.json を食う。ビルド順 Tools→Engine→Editor)
Step 2  C++: ResTexture = 生成 View + residency の薄いラッパ(シリアライズコード禁止)
        + RegisterEngineResourceTypes に RegisterType<ResTexture>() 1 行
Step 3  C#: TextureAsset([ZClass]/[ZField]。cook 設定は source にのみ存在)
        → Editor ビルド = SourceCodec / RegistryMeta 抽出 / TextureProductWriter が生成される
        + AssetTypeDescriptor 登録(拡張子・作成メニュー)
Step 4  C#: Importer(PNG/TGA → 正規化ピクセル → TextureAsset 保存。現行 IAssetImporter 契約)
Step 5  C#: TextureCooker(source→product 型ペア宣言 + 変換ロジック。
        出力は context.PublishProduct(writer, bulk) — ImportMap/ProductVersion/決定性/atomic は Publish)
Step 6  消費側結線(bridge)+ 検証 3 点: 決定性テスト(自動対象)/ golden fixture 1 個 /
        エディタ往復(import→保存→cook→runtime 表示)
```

書かないもの(フレームワーク/生成側): source codec・ProductWriter/View・ImportMap(依存
Visitor が型から機械判定)・ProductVersion・BuildKey・atomic publish・per-AssetId 直列化・
ロード状態機械・依存合流・ホットリロード配管・envelope 読み書き。

v1 対比で消える作業: 手書き SerializeRuntime / BakedSources 手動申告 /
Invalidate+DetachDependents の呼び分け / C++⇄C# のレイアウト手ミラー。

### 付録 A 補足: 依存を持つ型(Material)の場合

Texture は依存ゼロの最単純ケース。依存がある型でも**レシピに工程は増えない**:

- 実装者がやるのは「参照フィールドの型を選ぶ」だけ(`ZAssetRef<TextureAsset>` = Hard /
  Soft 型 = Soft)。依存申告コードは存在しない。
- 列挙 = Dependency Visitor(保存/cook 時に ImportMap を機械生成)。
  ロード = 行グラフ fan-out(Load は Hard 閉包の合流で完了)。
  再 cook = 参照(ProductDependency)は不要が正しい挙動・焼き込み(SourceDependency)のみ
  OpenDependency 自動記録で対象。
- 多段(レベル→Prefab→Material→Texture)も各段の ImportMap を辿って閉包全体が合流する
  (行グラフ共有 = 重複ロード/二重カウント無し)。
