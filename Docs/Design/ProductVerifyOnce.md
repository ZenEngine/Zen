# ZPRB の「開くときに一度だけ全部検証」— tessera を参考にしたシリアライザの改良

状態: **P1 実装済み(2026-10-07)。P2(呼び出し側の移行)はユーザー判断待ち。** 参考: [tessera](https://github.com/emrahsungu/tessera)
(Apache-2.0、commit 42ac6395 を参照。C# で書き C++20 がその場で読むゼロコピー形式。`docs/FORMAT.md` の Verification 節・
`cpp/include/tessera/tessera_reader.hpp` の Verifier)。方針は Codex の方針レビュー(トピック `serializer-tessera-direction`)を経た。

## 1. tessera の要点と Zen への当てはめ

| tessera の考え方 | Zen の今 | 判断 |
|---|---|---|
| **開くときに一度だけ全体を検証し、以後のアクセスは単純な読み**(「After one verification pass, every access is a plain load」) | ZPRB の `Open` はヘッダだけ検証し、可変長の参照は**使うたびに** `TryResolve` / `ResolveInto` / `ResolveOr` で検証(エンジン側の呼び出し 113 か所。それぞれが失敗の分岐を持ち、`ResolveOr` は破損を空として続行する) | **採用(本書の主題)** |
| 文字列の UTF-8 検証(任意) | ZPRB の文字列は (offset, length) で、UTF-8 は検証していなかった | **採用**(Open で検証)。0 終端は wire 変更になるので不採用 |
| 検証量の上限(共有された項目の再検証で検証量が膨らむのを止める) | 書き手は共有しないが、範囲の規則は共有を禁じていない | **採用(UTF-8 のバイト数の上限)**。深さの上限と二段の検証(DAG)は不要: ZPRB は「1 段 tail」(span 要素は span を持てない)で再帰が無い |
| 名前ハッシュでの照合による版の違いの吸収 | レイアウトハッシュ不一致 = Open 失敗 → 自動で再 cook(`ProductSchemaStamp`) | **不採用**: cooked は派生物で、再 cook が正。互換の層を持つと単一真実が崩れる |
| 既定値を省く presence ビット | 固定レイアウト | **不採用**: cooked の大きさの大半は bulk(頂点・テクスチャ)で、root の数十バイトを詰めても効かない(未計測だが比率は明らか) |
| 同じ文字列を 1 回だけ書く | 書き手は重複を書く | 保留(書き手だけの変更で入る = wire 不変。入れるなら §2.3 の上限を見直す) |
| 読み側でアロケーションしない | ZTFS の C++ 読み(`FieldTaggedReader`)は値の木を作る(名前・文字列・配列を確保) | 保留: **C++ 側の読みのコストは未計測**(`EditorPerfMeasurement.md` の level-open 0.1s はエディタ側の数字で、C++ の適用は測っていない)。計測してから判断 |

価値の主張は**安全性**(検証漏れ・部分適用の防止、呼び出し側の分岐の削減)であって、速度ではない(ZPRB の参照解決が
ボトルネックという計測は無い。呼び出し箇所の数は実行頻度を表さない)。

## 2. 設計(P1 = 実装済み)

### 2.1 生成する検証関数
- HeaderTool が型ごとに `ProductTraits<T>::VerifyReferences(ProductVerifier&, const T&)` を生成する(`CodeGenerator.cs`)。
  - `ProductStringRef` のフィールド → `CheckString`(範囲 + UTF-8)
  - `ProductSpan<ProductStringRef>` → `CheckStrings`(範囲 + 各文字列)
  - `ProductSpan<E>` → `CheckSpan`(範囲・整列)。E が参照を持つ product struct なら要素ごとに `ProductTraits<E>::VerifyReferences`
  - 直埋めした product struct が参照を持つなら、その型の `VerifyReferences`
  - 他の特殊化を呼ぶので、依存される型を先に出す(名前順を保てる所は保つ = 出力は決定的)
- `ProductVerifier`(`ProductBlob.h`、手書き): 範囲の規則は `detail::IsProductRangeValid` 1 か所(`TryResolve` も同じ関数 = 規則は 1 系統)。
- **1 段 tail の抜け道を塞いだ**: 以前は span 要素の**直下の**フィールドだけを検査していたので、要素に直埋めした product struct の
  中の span で迂回できた。`ProductTypeLayout.HasSpans`(直埋めを推移的に含む)で拒否する。
- **直埋めした product struct の版も親へ畳む**(`ComputeVersion` の `:embed=`)。以前は span 要素だけを畳んでいたので、直埋めした型の
  同じ大きさのフィールドの並べ替えを親の版が検出できなかった。この変更で **MeshProduct の版が変わった**(直埋めの型を持つ
  唯一の product)= 既存の cooked メッシュは自動で再 cook される(`ProductSchemaStamp`)。

### 2.2 `Resolve` の契約
- `ProductView<T>::Open` は**検証まで**行い、失敗なら `nullopt`(破損 = 再 cook 対象 / IPC はメッセージを 1 件破棄)。
- `Resolve(span)` / `Resolve(string)` は optional を返さない。**範囲検査は残す**(分岐 1 つ・失敗は `ZEN_CHECK` = 全構成で fatal):
  - 契約: 渡すのは**この view の blob から読んだ参照**(root のフィールド、またはこの view で解決した要素のフィールド)だけ。
    `ProductSpan` / `ProductStringRef` は公開の整数ペアなので、別の blob の参照・手で作った参照を型で防げない
    → 無検査にすると契約違反が黙って範囲外を読む。検査を残し、違反は fatal にする(Codex 指摘)。
  - 空(count / length = 0)は offset を見ない(既存の書き手・blob との互換)。
  - blob は view の寿命の間に書き換えないこと(`ProductStorage::MutableBytes` はロード時の充填用)。
- 呼び出し側から消えるのは**失敗の分岐**(「壊れていたら false を返す / 空として続ける」)。検証済みの参照で `Resolve` が fatal に
  なるのはプログラムの誤り(別 view の参照を渡した等)だけ。
- `TryResolve` / `ResolveInto` / `ResolveOr` は移行のために残す(P2 で呼び出し側を `Resolve` へ移して削除)。

### 2.3 検証量の上限
- 要素ごとに文字列を検証するので、多数の参照が同じ長い文字列を指す blob は O(参照数 × 長さ) の検証になる(1 段 tail でも起きる)。
- UTF-8 を検証したバイト数の上限 = blob の 16 倍 + 64KiB(tessera の `utf8_left_` の式)。超えたら Open 失敗。
  書き手は共有しないので、正しい blob は上限に届かない(共有しない文字列の合計 ≤ blob の大きさ)。

### 2.4 意味の変わった所
- **IPC**(`ResolveOr` の利用者 = EditorRuntime の SceneSync / PreviewSession / RuntimeOperation): 壊れた参照を 1 つでも持つメッセージは
  `Open` で拒否 = メッセージ全体を破棄(以前はその参照だけ空にして適用)。`EditorMessageDispatcher` がハンドラの前に Open するので、
  部分適用を防ぐ境界になる。ただし複数メッセージにまたがるシーン同期全体の原子性を保証するものではない。
- **ResProjectSettings**: `ResolveOr` で衝突チャネル / プリセットの破損を空の設定としてロード成功させていた(asset ロードで
  `ResolveOr` を使わない規約の違反)。Open の検証で拒否されるようになり、`Resolve` へ移した。
- wire は変えていない(バイト列は同じ)。C# の書き手・読み手は変更なし。

### 2.5 テスト(`EngineTests/ProductVerifyOnceTest.cpp`)
- **参照の位置の表を手で書く**(生成器と独立)。MaterialProduct の全 span・文字列・要素の中の文字列(10 か所)を 1 つずつ壊し、
  どれでも Open が失敗すること。生成器が 1 つでも検証を出し忘れたら、その行で落ちる。MaterialProduct の版を固定値で照合し、
  型が変わったら表の見直しを求める(生成された kSize との比較は再生成で一緒に変わるので合図にならない)。
- `AssetTests/ProductLayoutToolTest.cpp`: 実在の product に無い形を、一時フォルダの架空モジュールで HeaderTool を実際に走らせて確かめる —
  直埋めした型の中の文字列・`ProductSpan<ProductStringRef>`・依存順の出力 / 直埋めした型だけの変更(同じ大きさのフィールドの入れ替え)で
  親の版が変わる / 直埋めで 1 段 tail を迂回する宣言は生成時エラー。
- `AssetTests/FieldTaggedReaderTest.VarIntBoundariesMatchCSharp`: 10 バイトの UINT64_MAX は有効・10 バイト目のあふれは拒否・
  5 バイトの長さは有効・6 バイトと 0x80000000 以上は拒否。
- 整列違反 / 空参照の offset を見ない / 要素の文字列の不正 UTF-8 / 共有した長い文字列で上限に届く(共有しない同数なら通る)。
- ファズ: root と tail のバイトをランダムに書き換え、Open が成功したら全 `Resolve` が範囲内(範囲外なら fatal で落ちる)・文字列が UTF-8。
- 既存: `MaterialProductBlobTest.CorruptSpanResolvesToNulloptNotEmpty` は「壊れた span でも Open は成功」を前提にしていたので、
  `CorruptSpanFailsOpen` に改めた。
- `CoreTests/Utf8Test.cpp`: 8 バイト飛ばしの境界(全位置の不正バイト)と、独立実装(`StrCast` の UTF-8 デコード)との一致(乱数 2 万件)。
- 未実施: 生成器をわざと壊してテストが落ちることの確認(自動実行の権限で止められた。表のテストが同じ役割を持つ)。

### 2.6 ZTFS の C++ 読みの修正(方針レビューで見つかったもの)
- varint: C++ は 10 バイト目の上位ビットを黙って捨てていた(C# は拒否)。64bit は C# `ReadVarULong`、長さ・個数は `ReadVarInt32` +
  「負なら不正」と同じ判定(`Var32`。0..INT32_MAX)にそろえた。素の `int` も除いた。
- UTF-8 検証を `ZnCore/Strings/Utf8.h`(`IsValidUtf8`)へ移し、ZTFS の名前と ZPRB の文字列で共有。

### 2.7 ライセンス表記
- tessera のコードを基にしたのは 2 か所: `Core/Private/Strings/Utf8.cpp` の ASCII 8 バイト飛ばし(`Verifier::valid_utf8`)と、
  `ProductBlob.h` の上限の式(`utf8_left_`)。どちらも `// @thirdparty Begin - tessera` 〜 `End` で囲み、基にしたもの・
  著作権表示(Copyright (c) Tessera contributors.)・Apache-2.0・全文の場所・変更点を書いた。
- 全文: `Engine/Sources/Core/Private/Strings/tessera.LICENSE.txt`(tessera の LICENSE の複製)。記録: 各ファイルと同じフォルダの
  `tessera.tps`(`Core/Private/Strings/` と `Asset/Public/ZnAsset/`)。
  tessera に NOTICE ファイルは無い(commit 42ac6395 の clone で確認)。
- 「開くときに一度だけ検証」「文字列の UTF-8 検証」という**考え方**はコードではないので囲まない。生成器・検証器のコードは
  Zen の既存 `TryResolve` の規則を一本化したもの。

## 3. 段階

| 段 | 内容 | 状態 |
|---|---|---|
| P1 | 検証器 + 生成 + Open が検証 + `Resolve` + 1 段 tail の抜け道と版の畳み込みの修正 + テスト | 済 |
| P2 | 呼び出し側(113 か所)を `Resolve` へ移し、失敗の分岐を消す。`TryResolve` / `ResolveInto` / `ResolveOr` を削除 | ユーザー判断待ち |
| P3 | 書き手の文字列の重複排除 / ZTFS のゼロコピー view(C++ 側を計測してから) | 保留 |

## 4. 採らなかった案
- ZPRB を tessera 形式に置き換える: 書き手(C# 生成)・Res 契約・IPC・cook キャッシュの全部に波及する一方、計測上の利点が無い。
- 名前ハッシュでの版吸収: §1 のとおり(再 cook が正)。
- 無検査の `Resolve`: §2.2 のとおり(参照が公開の整数ペアである限り、契約違反を型で防げない)。

## 5. 未決(ユーザー判断)
1. P2(113 か所の書き換え)まで進めるか、P1 で止めて新しいコードから `Resolve` を使うか。
2. IPC の「壊れた参照があればメッセージ全体を破棄」(P1 で既に効いている)でよいか。
