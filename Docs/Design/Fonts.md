# Fonts — フォントアセットと実行時テキスト契約

対象: フォントを「パス直読みのファイル」から「アセット → 実行時フォント構成」へ移す計画。
進め方は **実行時の契約を先に固め(Phase 1)、アセットはその入力データとして後から作る(Phase 2 以降)**。
Phase 1 はアセット無し(ファイルから組み立てた構成)で、複数言語・複数 UiRoot・構成差し替えまで検証する。

関連: [UiToolkit.md](UiToolkit.md)(A2 テキストスタック・SDF 不採用の決定)、[AssetSystemV2.md](AssetSystemV2.md)。

---

## 0. 現状(2026-09-23 時点のコード)

| 項目 | 現状 | 場所 |
|---|---|---|
| 読み込み | `Assets/Fonts/NotoSansCJKjp-Regular.otf` をパス直読み。FreeType 用と ImGui 用で 2 回読む | `Ui/Private/UiSystem.cpp:592-608`, `Ui/Private/ImGuiRenderer.cpp:123-164` |
| 登録 API | `RegisterFont(family, weight, italic, path)` / `AddFallbackFont(path)`。`FT_New_Face(path)` のみ(メモリ登録なし) | `UiCore/.../FreeTypeFontProvider.h:50-53` |
| 書体選択 | family 一致の中で weight 距離+italic 不一致ペナルティ最小 | `FreeTypeFontProvider.cpp:290-318` |
| フォールバック | **コードポイント単位**で「主書体にグリフがあれば主書体」→ fallback 順 → 全登録。結合文字・異体字セレクタ・ZWJ 列も別書体へ割れうる。言語は見ない | `FreeTypeFontProvider.cpp:321-343`, `:465-492` |
| 言語 | HarfBuzz へ明示的に渡していない。`hb_buffer_guess_segment_properties` は言語未設定時に**プロセスのロケール**を使う=マシン依存 | `FreeTypeFontProvider.cpp:503` |
| 整形キャッシュキー | text / family / size / weight / italic / wrapWidth / contentScale | `FreeTypeFontProvider.cpp:667-676` |
| グリフキャッシュキー | `(faceIndex << 48) | (pixelSize << 32) | glyphId`。faceIndex は登録配列の添字(構成を差し替えると再利用され古いエントリと衝突する) | `FreeTypeFontProvider.cpp:404` |
| 世代 | `GetGlyphCacheVersion` 1 本(アトラス成長・スケール変更で進む) | `UiFontProvider.h:142` |
| 更新経路 | 世代不一致は **Paint 内でだけ**再整形(`UiTextBlock.cpp:61`)。`MeasureContent` は世代を見ない。`UiRoot::UpdateLayout` は `NeedsLayout()` が無ければスキップ(`UiRoot.cpp:236`)、`PaintIfNeeded` は再描画要求が無ければスキップ(`UiRoot.cpp:286`)。→ 世代を進めるだけでは寸法が古いまま/描画が起きない | |
| スケール | provider の状態(`SetContentScale`)。UiSystem がメイン窓のスケールで設定し、全 UiRoot(サブ窓含む)が同じ provider を共有 | `UiSystem.cpp:855,1015,1109` |

---

## 1. 層構造(決定)

```
Zen.FontFace ──AssetRef── Zen.FontFamily ──AssetRef── Zen.FontRegistry
 ファイル 1 個              書体宣言の集合               役割名 × 言語 → Family、フォールバック、別名
```

| 層 | 持つもの | 持たないもの |
|---|---|---|
| FontFace | フォントファイルのバイト列(.ttc 丸ごと)、読み込み方針、name/OS/2 由来の**読み取り専用**情報、著作権/ライセンス文字列 | family/weight の上書き、ヒンティング、補正値 |
| FontFamily | 宣言の列 {Face, faceIndex, weight, style, unicodeRanges, メトリクス補正} | 登録名(名前はレジストリが付ける) |
| FontRegistry | 役割名 → {言語 → FontFamily}、言語別フォールバック列、既定役割、描画既定値、別名 | — |

原則:
- **元データと生成物を分ける**。アトラス・事前焼き・subset はキャッシュ/派生物であり、アセットの素性に書き戻さない(バイナリ+ロック運用で差分が出続けるのを避ける)。
- **UiCore はアセットを知らない**。UiCore は §2 の `UiFontCollection` だけを受け取る。アセット → collection の変換は Engine/Ui 側。
- **UI は役割名で要求し、依存はレジストリの AssetRef で追跡する**(名前指定と依存追跡は両立する)。
- 照合規則は CSS Fonts Level 4 を参考にするが、準拠は目標にしない。

---

## 2. 実行時契約(Phase 1 で固める)

### 2-1. UiFontCollection: 不変スナップショット

```
UiFontCollection (不変・TRefCountPtr で共有)
  blobs[]    : TRefCountPtr<UiFontBlob>     // バイト列の所有者。FreeType の face より長生きする
  faces[]    : { blob, faceIndex }           // 書体 = (blob, 番号)
  families[] : { entries[]: { face, weight, italic, unicodeRanges[] } }
  roles      : 役割名 → { locale → family }   // 別名は構築時に平坦化済み(§2-3)
  fallback   : locale → family[]              // 明示フォールバック列
  defaultRole
```

- **所有権**: collection はバイト列を所有する(`UiFontBlob` の参照カウント)。provider は collection を 1 個保持し、そこから開いた `FT_Face`/`hb_font` の寿命を collection に従属させる。古い collection の解放は、provider がそれ由来の face・キャッシュをすべて捨てた後。
- **差し替え**: `provider.SetCollection(collection)` は **UI スレッド・フレーム境界**(Measure/Paint の外)でのみ呼ぶ。Shape 中の差し替えは契約違反(Debug で assert)。
- **差し替え時の provider 処理**: 整形キャッシュ全破棄、グリフキャッシュ全破棄、アトラスページの内容を初期化(ページ/テクスチャは再利用)、hb_font キャッシュ破棄、構成世代 +1、アトラス世代 +1。
  - グリフキャッシュの face 識別子は collection 内の添字ではなく「collection 世代+添字」相当にし、差し替え前後で衝突しないことを型で保証する。
- 既存の `RegisterFont(path)` はテスト/移行用に「ファイルから collection を組む」ビルダーとして残す。

### 2-2. テキスト文脈(要求側)

| 項目 | 置き場所 | 備考 |
|---|---|---|
| 役割名(ファミリ要求) | `UiFontDesc.family` | 文字列のまま(既存シリアライズ互換)。空=既定役割 |
| weight / italic / size | `UiFontDesc` | 既存 |
| 言語 | `UiRoot` の既定言語 → ウィジェット単位の上書き(`UiTextBlock` 等) | Shape の入力へ渡す |
| 方向 | 同上(初版は LTR 固定だが**入力の形には持つ**) | |
| コンテンツスケール | **UiRoot ごと**。provider の状態から外し、Shape の入力にする | 複数 UiRoot/異 DPI 窓の前提 |
| ヒンティング/描画方式 | レジストリの描画既定値。初版は 1 種固定でもキーには持つ | §2-5 |

- `Shape` の入力は「テキスト + 範囲ごとの属性列(言語・方向。将来は書体要求も)」を表せる形に広げる。**初版で使うのは全体 1 範囲(ウィジェット単位の上書き)だけ**。部分範囲の言語上書きは入力形だけ用意して未実装。
- HarfBuzz へは言語・方向・スクリプトを**必ず明示**する(`hb_buffer_set_language`/`set_direction`/`set_script`)。プロセスロケールに依存させない。

### 2-3. 解決規則

**言語タグの照合**(BCP 47、大文字小文字無視):
1. 完全一致(`zh-Hant-TW`)→ 末尾サブタグを 1 つずつ落とす(`zh-Hant` → `zh`)→ `*`。
2. 中国語の地域→文字体系の正規化を先に行う: `zh-TW/zh-HK/zh-MO` → `zh-Hant-*`、`zh-CN/zh-SG` → `zh-Hans-*`。スクリプト無しの `zh` は `zh-Hans` 扱い。
3. 言語未指定(空)は `*` のみを見る。

**役割の解決**:
1. 役割名 → (別名なら正規名へ。collection 構築時に平坦化済みなので 1 回の引き当て)。
2. 正規名が無い → 既定役割で解決し、**1 回だけ警告**(役割名ごと)。
3. 役割は在るが言語一致なし(`*` も無い)→ 既定役割の同言語で解決、それも無ければ既定役割の `*`。
4. 何も無い(collection 空)→ 現行どおり近似メトリクス・描画なし。

**Family 内の書体選択**(静的フォントのみ): italic 一致を優先し、weight は CSS 規則(要求 400 → 400〜500 を昇順 → 400 未満を降順 → 500 超を昇順。要求 <400 は降順優先、>500 は昇順優先)。unicodeRanges を持つ宣言は範囲内の文字にだけ候補となる。

**フォールバックとクラスタ**:
- 書体の割り当て単位は**書記素クラスタ**(`UiUnicode.h` の境界)。コードポイント単位では割らない。
- クラスタの書体 = 次の順に最初に見つかったもの:
  1. 主書体(役割×言語で選んだ Family 内の選択書体)がクラスタ全体を持つ
  2. 同 Family 内の他宣言(unicodeRanges)
  3. 言語のフォールバック列 → `*` のフォールバック列(各 Family 内で同じ書体選択)
  4. どれも全体を持たない → **基底文字**を持つ最初の書体
  5. 基底文字も無い → 主書体(豆腐)
- 「全体を持つ」判定では既定無視可能文字(ZWJ・異体字セレクタ等)は必須にしない。

**プロジェクトによる上書き**(Phase 2、レジストリ合成):
- エンジン既定レジストリの上にプロジェクトレジストリを重ねる。上書き単位は **(役割, 言語) の 1 項目**と**言語ごとのフォールバック列 1 本**(列は丸ごと置換、要素マージはしない)。既定役割・描画既定値はプロジェクトが在れば置換。
- 別名: 循環・参照先欠落は **cook エラー**。cook で正規名に平坦化し、実行時 collection には「名前 → 正規名」の 1 段表だけを渡す。UiLayout の cooked 出力は書き換えない(全レイアウトがレジストリに依存するのを避ける)。

### 2-4. 世代と更新経路

世代を 2 本に分ける:

| 世代 | 進む契機 | 受け手の処理 |
|---|---|---|
| **構成世代** | collection 差し替え、UiRoot の既定言語変更、コンテンツスケール変更 | 全レイアウト無効化+テキスト系の整形キャッシュ破棄+再描画要求 |
| **アトラス世代** | アトラスの成長・初期化 | 現行どおり Paint で UV 再取得(再計測・再レイアウトはしない) |

- 構成世代の通知は **UiRoot が受けて配る**(`UiRoot::OnFontConfigurationChanged()`): 全レイヤーの `InvalidateMeasure` 相当+テキスト系ウィジェットへ整形 dirty+`RequestRepaint`。ウィジェットが毎フレーム世代をポーリングする形にはしない。
- 複数 UiRoot が 1 provider を共有する前提で、provider 側の変更は全 UiRoot へ届ける(UiSystem が配る)。ウィジェット単位の言語上書きの変更は、そのウィジェットの Measure 無効化のみ。
- `UiCacheLayer` の再生条件は現行の「グリフ世代」をアトラス世代に読み替える(構成変更時は上記で再記録される)。

### 2-5. キャッシュキー

| キャッシュ | キー(構造体) | 入れないもの |
|---|---|---|
| 整形結果 | テキスト、言語・方向(範囲属性列)、フォント要求(役割・weight・italic・size)、折返し幅、コンテンツスケール、構成世代 | グリフ画像の条件 |
| グリフ画像 | 解決済み書体 ID、グリフ ID、物理ピクセルサイズ、ヒンティング、描画方式 | 言語(整形後の書体・グリフ ID に反映済み) |
| hb_font | 解決済み書体 ID、物理ピクセルサイズ | |

- 可変軸・サブピクセル位置・SDF 等を後で足すと、キー項目・アトラス・描画経路の変更は発生する。**構造体にまとめて変更範囲を局所化する**までが本設計の約束で、「無変更で追加できる」とは約束しない。

---

## 3. Phase 1 — 実行時(アセット無し)

範囲:
1. `UiFontCollection`(不変・所有権・差し替え契約)と、ファイルから組むビルダー。`FT_New_Memory_Face` 化。
2. テキスト文脈: UiRoot 既定言語+ウィジェット上書き、Shape 入力の範囲属性化、HarfBuzz への言語・方向・スクリプト明示、スケールの UiRoot 化。
3. 解決規則(§2-3): 言語照合、役割解決、CSS 流 weight 照合、**書記素クラスタ単位のフォールバック**。
4. 世代 2 本と構成変更の更新経路(§2-4)。
5. キャッシュキーの分離(§2-5)。
6. UiSystem は Phase 1 ではビルダーで現行の Noto を 1 役割・`*` として組む(見た目は現状維持)。

受け入れテスト(UiCoreTests):

| テスト | 検証対象 |
|---|---|
| **役割の解決**: 同じ役割を `ja` / `zh-Hans` で要求し、意図した別の書体が選ばれる(書体 ID で比較。グリフ ID では比較しない) | レジストリ/解決規則 |
| **言語による整形**: 同一書体で `locl` に対応する既知の文字(例: U+76F4 直, U+9AA8 骨)を `ja` / `zh-Hans` で整形し、それぞれ期待するグリフが選ばれる | HarfBuzz への言語伝達 |
| 言語照合: `zh-TW` → `zh-Hant`、`ja-JP` → `ja`、未登録 → `*`、役割欠落 → 既定役割+警告 1 回 | §2-3 |
| クラスタ: 結合文字(例: `e` + U+0301)、異体字セレクタ付き漢字、ZWJ 絵文字列が書体境界で割れない | フォールバック |
| 構成差し替え: 差し替え後の次フレームで寸法・表示が更新される(Measure 結果が変わる/再記録が起きる) | 更新経路 |
| 言語変更: UiRoot 既定言語の変更で同上 | 更新経路 |
| アトラス成長のみ: 再レイアウトが**起きない** | 世代の分離 |
| 複数 UiRoot: 異なるスケール・言語の 2 root が同一 provider で互いの結果を壊さない | スケール UiRoot 化 |
| 所有権: 差し替え後に旧 collection が解放され、旧書体参照が残らない(Debug のリーク検出) | §2-1 |
| **定常フレーム**: 変更の無いフレームで、再整形 0・フォント起因の再計測/再レイアウト 0・描画リスト再構築 0・テキスト系の新規メモリ確保 0(世代比較などの CPU 処理は許容) | 性能 |

テスト用フォント: `locl` テストには地域別字形を持つ書体が要る。現行の `NotoSansCJKjp-Regular.otf` に `locl`(SC/TC/KR 字形)が入っているかを**最初に確認**し、無ければ簡体字版を追加する。役割解決テストには別書体が 2 つ要る(JP と SC、または小さな検証用フォント)。

---

## 4. Phase 2 以降(アセット)

**Phase 2 アセット**
- `Zen.FontFace`: bulk[0]=ファイル、`LoadingPolicy`(初版は Resident のみ実装、列挙値だけ Stream を用意)、`Faces[]` 情報(family/style/weight/italic/unitsPerEm/ascender/descender/lineGap/グリフ数/可変か)、copyright/license。
- `Zen.FontFamily`: `Entries[]`(Face, faceIndex, weight, style, unicodeRanges, メトリクス補正)。「FontFace から作成」で情報から自動記入。
- `Zen.FontRegistry`: 独立アセット(cook 起点)。`Roles[]`(名前 → {locale → AssetRef<FontFamily>})、`Fallback`、`DefaultRole`、`RenderDefaults`、`Aliases`。
- cook: FontFace は `FontCookHost` DLL(FreeType で開けることの検証+情報抽出)。Family/Registry は C# 生成 writer。別名の平坦化・循環/欠落エラー。
- エディタ: `ZenEditor.Fonts`(インポーター .ttf/.otf/.ttc、cooker、モジュール登録)。

**Phase 3 結線**: エンジン既定レジストリ+Noto 取り込み、UiSystem/ImGui をアセット経由に、ハードコードパス削除、再インポート → 構成差し替え(§2-4 の経路)。

**Phase 4 エディタ**: 役割名ドロップダウン、UI 内の役割名の cook 検証、プレビュー(サンプル文・言語切替・メトリクス)、サムネイル。

**後段(範囲外)**: 可変軸、Stream 読み込み、subset(言語別固定文字セット方式)、グリフ事前焼き/ウォーム、SDF/MSDF、部分範囲の言語上書き UI、RTL/BiDi、テキスト装飾(アウトライン等)。

---

## 5. 未決事項

- メトリクス補正(size-adjust 等)を Phase 1 の collection に入れるか(Phase 2 の宣言項目には入れる)。
- 描画既定値(ヒンティング)をサイズ閾値で切り替えるか、役割ごとに持つか。
- アトラス初期化時、UiFontAtlasUploader が「ページ内容の全消去」を扱えるか(現状は追加のみ前提)。Phase 1 冒頭で確認。
- Engine 既定レジストリとプロジェクトレジストリの探索場所(プロジェクト設定の仕組みを確認して決める)。
