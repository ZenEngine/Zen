# Zen エフェクトシステム(VFX)設計

作成: 2026-08-22 / **全面改訂: 2026-09-23**(講演調査と設計レビューを反映。旧版の「組み込みブロック+ノードグラフ」方針は廃止)

方針(一行): **画面は簡潔に、実行上の区別は内部で正確に扱う。構造はデータ、処理は Slang。**

- 編集はスタック(アセット上のデータ)。モジュールの中身は 1 ファイル = 1 モジュールの Slang ソース。ノードグラフは作らない。
- ゲームとの境界は型付き Inputs と Channel だけ。エフェクト側はゲーム状態を読まない。
- 最適化(実行方式の自動選択・経路の二重化・保存属性の最小化)は、**契約を先に固め、動くものを計測してから**入れる。
  契約が正しければ、最適化を後から入れてもモジュールを書き換えずに済む。

参照ポリシー: 他エンジン/他社は公開ドキュメント・講演資料レベルの概念参照に留める(ソースは読まない)。
コード・コメント内での製品名比較は禁止。出典は付録 A。

---

## 0. 背景(何を根拠にこの形にしたか)

- **コードで書くモジュールには出荷タイトルの前例がある**: パーティクル型 1 つ = HLSL を含むテキストファイル(Housemarque)、
  テキストの式言語 → PSSL の compute(Sucker Punch)、式 → バイトコード/HLSL(Bungie、Naughty Dog)。
- **コードで書く方式の弱点は「見えにくさ」**(Naughty Dog が旧マクロ言語の反省として挙げた点)。
  パラメータ・カーブ・コストを UI で見えるようにして補う(§6)。
- **属性の読み書きは明示宣言にする**。ソースから推定する方式は、ヘルパ関数に属性を渡すケースや、共有モジュールで
  レイアウトが違うケースに弱い(Unity VFX Graph Custom HLSL の既知の制約)。
- **イベントは「システム間で共有するバッファ+それを読んで spawn するジョブ」が単純で、まとめて処理しやすい**
  (TLOU2 の spawn-hint バッファ)。着弾をまとめる用途(Niagara Data Channels)も同じ形で表せる。
- **状態を持たない高速経路**(Niagara Lightweight Emitters、UE 5.4 で Experimental。固定モジュールのみ)は有望。
  ただし、汎用コードのモジュールで同じ軽さを出せるかは **Zen 側で検証が必要な仮説**として扱う(§3-3)。

---

## 1. 構造(ユーザーに見える語彙)

```
Effect(アセット。型名 Zen.Effect。ゲームが spawn する単位)
 ├ Inputs  … ゲームへ公開する型付きパラメータ(float/vec/color/bool/asset 参照)
 ├ Bounds  … 固定 bounds(エディタの「計測して設定」で決める)
 └ Part[]  … 粒の集団 1 つ
     ├ Spawn     … いつ・何個(Rate / Burst / PerDistance / FromChannel)
     ├ Behavior  … Init / Update / Evaluate のモジュールスタック
     └ Look      … Renderer[](1 つ以上。Sprite(v0)/ Mesh / Ribbon は後続)+ マテリアル参照。並び = 描画順
```

- System / Emitter の各ステージ、エミッタ単位のスクリプト、多層の名前空間は**作らない**。
  モジュールから見えるのは `p`(粒の View)、`ctx`(時刻・Effect 変換・Inputs・乱数)、自分の `[Param]` の 3 つだけ。
- Part は Effect の中にインラインで持つ。**使い回しは Part 単体のアセット化ではなく、別の Effect への参照で行う(§1-1)**。
  継承(構造の差分管理)は必要な制作例が出てから判断する。

### 1-1. Effect の参照(再利用。2026-09-24 設計・R1 実装済み)

**考え方**: 使い回す単位と、使う側から変えられる範囲を別々の判断として決める。
- **単位 = Effect**。Part が 1 つだけの Effect も部品になる。煙 1 つも「火花+煙+閃光」のセットも同じ操作で扱う。
- **変えられる範囲 = 子の公開 Inputs と配置だけ**。中身(モジュール・値・構造)を変えたいときは、参照先を直すか
  「切り離して編集」(子の Part を新しい id でインラインへコピーし、参照を外す。乱数は変わってよい)。
  モジュール単位の上書きや継承は入れない。

```
Effect
 ├ Inputs / Bounds / Channels
 ├ Part[]       … 直接編集する粒の集団
 └ Reference[]  … 別 Effect の参照(同じ Effect を何度でも)
     ├ Id         … 固定の Guid(乱数の salt・Channel の分離・診断の位置。並び順は使わない)
     ├ Effect     … 参照先(中身を cook で焼き込む依存。ランタイムは参照先を別にロードしない)
     ├ Transform  … 親 Effect ローカルでの配置(位置・回転・一様スケール)
     └ Inputs     … 子の Input ごとに「定数」か「親の Input」を結び付ける(無ければ子の既定値)
```

**R1 の合格条件**(設計と検証の基準): 煙の Effect を 1 つの Effect に 2 回参照し、色(Input)と位置を別々に設定する。
2 つの煙は違う動きをする(乱数がずれている)。元の煙を直して保存すると、使っている側も作り直されて両方に反映される。

**決めごと(R1)**
1. **cook で平らに展開する**。子の Part を親の Part の並びへ足す(ランタイムの Effect は 1 インスタンスのまま)。
   ランタイムに足すのは Part ごとの次の 3 つだけ(`EffectPartDesc` と Part 定数)。
   - `placement`: 参照の配置。cook が計算した行列の列(軸 X / Y / Z・位置)を product(`placementAxis*` / `placementPosition`)で運び、
     binder が `Matrix44f::FromColumns` で組む。Part の変換 = インスタンスの変換 × 配置(前フレーム分も同じく掛ける)。
   - `seedSalt`: 参照の Id から作る。インスタンスの seed に混ぜる。直接の Part は 0(= 今と同じ乱数)。
     並べ替えても、別の参照を足しても、既存の参照の乱数は変わらない。
   - `inputBase`: その Part が読む Input 領域の先頭(`EffectDispatchConstants.inputBase`。`EffectInput*` がこれを足して読む)。
2. **Input の配置**: 親の Input 領域の後ろに、参照ごとに子の Input ブロックを子のレイアウトのまま置く。
   子のカーネルは子のレイアウトの相対オフセットで読む(`inputBase` + オフセット)ので、展開先に依らない。
   - 定数の結び付けと未結び付けは、cook がそのブロックの初期内容に書く。Input 領域全体の初期内容は product の
     `inputInitial`(親の Input の既定値も含む。binder はこれをそのまま使う)。
   - 親の Input への結び付けは「コピー表」(親のオフセット → 子のオフセット、16B 単位)として product に持つ。
     binder が親の Input を書くときに、結び付いた子の欄にも同じ値を書く(型は同じものだけ結べる。cook で検査)。
   - 子の Input を C# の `SetInput` で直接指すことはできない(R1。窓口は親の Input だけ)。
3. **Channel**: 子の Channel は参照ごとに分離する。展開時に子の Channel 名を参照ごとの別名(番号)へ付け直して、親の Channel の
   後ろに足す。Channel 番号は param blob(spawner 表と `EffectChannel` パラメータの値)にあり、カーネルには焼かれていない
   (2026-09-24 にコードで確認。§5 の検証項目でも確かめる)。親と子の間で Channel はつながない(R1)。合計が上限
   (16 本)を超えたらエラー。容量(`ChannelCapacity`)と世代の上限は親の値を使う。子の値と違えば警告。
4. **再生・停止**: 子の Part は親と一緒に再生・停止する(`playing` は Effect で 1 つ)。子ごとの独立再生は作らない。
5. **Bounds**: 親の固定 bounds と、各参照について「子の bounds を参照の配置で変換した AABB」の和。cook が計算する。
6. **入れ子は 1 段だけ**: 参照先の Effect がさらに参照を持っていたらエラー(`ZFX0010`。黙って無視しない)。
   自分自身の参照もエラー。多段は需要が出てから(そのとき循環の検出を一般化する)。
7. **依存と作り直し**: 参照先は `AssetCookContext.OpenDependencySource` で開く(焼き込み依存)。cook マニフェストに参照先の
   ソースのハッシュが入り、子を直したら親も再 cook される。product の ImportMap には参照先を出さない(ランタイムは
   参照先をロードしない)。参照先の Part のマテリアルは親の Hard import に入る。展開は親の cook の中で行い、子の cooked 産物は
   読まない(子のソースから直接コンパイルする。同じ生成ソースのコンパイルは 1 回にまとめる)。
   参照の引き方は `EffectReferenceResolver`(cook = 依存の記録つき、エディタ = `IEffectDocumentRegistry` に DI で渡す索引 +
   マウント、CLI の compile / apply / simulate = 索引)。解決できない経路で参照があればエラー(黙って飛ばさない)。
8. **編集と診断**: 参照から出た診断は `EffectDiagnostic.Reference`(参照の Id)を持ち、メッセージは「参照 'X'(参照先): …」。
   スタックでは参照の行に印が付く。Part の統計・Channel の名前は `参照名/Part名`・`参照名/Channel名`。
   エディタの Live は親の中身だけを映す(子を別タブで編集中でも、親のプレビューには保存するまで映らない。R1)。
9. **エディタ**: スタックの「+ Effect」で参照を足し、Part の後ろに参照の行(有効 / 名前 / 参照先)を出す。詳細 = 参照先
   (Effect のピッカー。自分自身は候補に出ない)・名前・配置(位置 / 回転 / スケール)・参照先の Input ごとの結び付け
   (Default / Constant / ParentInput。親の Input は型が同じものだけ候補)・「Detach and edit here」
   (`EffectDocument.DetachReference`: 参照先の Part を新しい id でコピー。参照先の Input を読むパラメータは結び付けの先 =
   親の Input か定数へ付け替え、参照先の Channel は「参照名 + Channel 名」で足す。配置がある参照は Part に配置を持ち込めない
   ので切り離さずに理由を出す)。TOML は `[[references]]`(`effect.dump` / `apply` / `edit` で往復)。

**検証項目(R1)と結果(2026-09-24)** — テストは `ZenEditor.Tests/EffectReferenceTests.cs`(13 件)
- 合格条件: テストで 2 つの Part の seedSalt / inputBase / 配置が別、子の Input ブロックに色が入る、生成ソースと param blob が同じ。
  実機: スタンドアロン(`preview.effectfile`)で赤が左 1.5m・青が右 1.5m、形が違う(乱数がずれている)。エディタでも
  `assets open` → プレビューに 2 つ、`effect.edit` で青 → 緑・+3m が Live で反映(ファイルは元のまま)。
  `effect.simulate` で 2 Part とも粒が生まれ、NaN・bounds 外れなし。
- **カーネルの共有**: 同じ子を 2 回参照して cook すると、2 組の Update / Evaluate の DXIL がバイト単位で同じ(同じ CAS chunk)。
  子を単独で cook したときとも同じ。ランタイムの PSO は内容ハッシュで引く(`PsoCache::GetOrCreate`)ので同じ DXIL は同じ PSO。
  PSO の個数をランタイムで数える確認はしていない。
- Channel の分離: テストで参照ごとに Channel 番号(spawner 表と `EffectChannel` の値)が別、生成ソースは同じ。
  **GPU 上で「片方のイベントがもう片方に漏れない」ことはまだ実機で見ていない**(破片はレベルの深度が要る)。
- 並べ替え・参照の追加で既存の参照の seedSalt が変わらない(テスト)。
- 2 段の入れ子・自分自身の参照・見つからない参照先・解決の無い経路はエラー(テスト)。
- 子のソースが親の cook マニフェストの依存に入る(テスト + 実機の `zen cook` のマニフェストで確認)。
- PSO を共有しても、粒のバッファと dispatch は参照の数だけ増える(減らない)。統計とメモリの表示は Part ごとに出る。

---

## 2. 実行の契約(最重要)

### 2-1. 段階

```
Init     → 出生情報と初期状態を作る(誕生時に 1 回)
Update   → 保存する状態を更新する(毎フレーム)
Evaluate → 出生情報・現在の状態・年齢から、そのフレームの表示値を作る
Render   → 表示値を描く
```

- **Evaluate が変更した値は、次フレームの Update に戻さない。**
  これで「積分で動く基準位置(Update)+見た目だけの揺れ(Evaluate)」や「年齢による色変化」を素直に組める。
  同じ属性を Update と Evaluate の両方が書いてよい(Evaluate が書くのは表示用のコピー)。
- **Evaluate は副作用を持たない純関数**。イベント送信・外部への書き込み・乱数ストリームの前進はできない。
  Evaluate をどこで実行するか(compute で 1 回評価して描画と共有するか、頂点シェーダで評価するか)は契約に含めない。
  **実装の自由**として残す。

### 2-2. 属性の 3 分類(「いつの値か」)

| 分類 | 書けるのは | 寿命 | 例 |
|---|---|---|---|
| **出生情報(Birth)** | Init だけ | 粒の寿命中は不変で保持 | BirthTime, BirthPosition, InitialVelocity, Seed 由来の値, 出生時に取り込んだ Input |
| **更新状態(State)** | Init(初期値)と Update | 次フレームへ渡す | Position, Velocity, Age |
| **表示値(Display)** | Evaluate | 毎フレーム作り直す。State へ戻さない | Color, Size, 表示用 Position(揺れ込み) |

- 分類は属性名ごとに 1 つ。**Update が書く属性は State、Init だけが書く属性は Birth** と cook が判定する。
  どちらにも当てはまらず Evaluate だけが書く属性は Display になる。
- **出生時の値と現在値は同じ場所に置かない。** 出生時の速度が要るなら、`Velocity`(State)とは別に `InitialVelocity`
  (Birth)を読む。Update が書いた時点で出生情報が失われるのを、名前の分離で防ぐ。
- 標準属性(Position / Velocity / Color / Size / Age / Lifetime / BirthTime / InitialVelocity / SpriteRotation /
  SubUVIndex / UniqueId …)はレジストリに登録する。独自属性はモジュールが `[Attribute("Heat", float)]` で宣言する。
- **初期実装では保存を保守的にする**: Birth と State はすべて保存する。最小化(Evaluate だけが読む Birth を再計算に
  置き換える等)は §3-3 の最適化で行う。まず正しい見た目を優先する。

### 2-3. Inputs と乱数

- **Input の取り込み方を 2 種類に分ける**:
  - `Birth`: 出生時に値を取り込み、Birth 属性として保持する(例: 発射時の銃口の色)。
  - `Current`: 毎回その時点の値を読む(例: 全体の強さのフェーダ)。
  既定は、Init から参照すると Birth、Update/Evaluate から参照すると Current。モジュールのパラメータの結び付けで上書きできる。
  この区別が無いと、後から実行方式を変えたときに見た目が変わる。
- **乱数は再現可能**: `ctx.random(stream)` = hash(粒の UniqueId, Effect インスタンスの seed, **スタック上のモジュールインスタンスの
  Guid**, stream)。Update 用はさらにフレーム番号を混ぜる。モジュール番号ではなく Guid を使うので、並べ替えても既存の乱数は変わらない。
  Evaluate の乱数は出生時の値から作れるもの(フレーム番号を混ぜない)だけ。
  「乱数範囲」パラメータはどの段階でも粒ごとに固定の鍵から引く(Update で使ってもフレームごとに値が変わらない)。

### 2-4. 純粋性と参照制限 — 機械的に保証する範囲と規約の範囲

Slang はグローバルなシェーダパラメータや書き込み可能なバッファ、ディスクリプタヒープを直接扱えるので、
引数の型を絞るだけでは外部の書き換えを防げない。契約は次のとおり:

> モジュールは、`p` / `ctx` / 自分の `[Param]` で与えられた入力・リソースだけを参照できる。外部への書き込みは、
> Update/Init の `ctx.emit` 以外は禁止する。違反は cook で検査する。

| 範囲 | 内容 | 方法 |
|---|---|---|
| **機械的に保証(E0)** | モジュールファイルにグローバルなパラメータやリソースが無い | 生成カーネルのリフレクションに骨格の `gEffect` 以外のグローバル引数が無いこと(`ZFX0001`。未使用の宣言も出る) |
| 〃 | Evaluate の `ctx` に emit/書き込み API が無い | 段階別の Context 型(`EvaluateContext` には無い) |
| 〃 | 宣言していない属性にアクセスしていない | モジュール別に生成する View 型(宣言した属性だけを持つ) |
| 〃 | 書き込みの宣言が段階と合っている(Evaluate で Birth/State を書いていない等) | View のフィールドを段階に応じて読み取り専用にする |
| **機械的に保証(2026-09-23 レビュー後)** | モジュールが名前を書けるのは取り決め(`EffectModule.slang`)の公開 API と `ZnShaders.Core.*` だけ(骨格 `EffectSimulation` の粒バッファ・リスト・`gEffect` などは不可) | cook が Part ごとに**取り決めしか見えない翻訳単位**(`EffectCodeGenerator.GenerateProbe`)でもモジュールをコンパイルする。本番のカーネルが通って検査用だけが落ちたら `ZFX0003`(カーネルは cook に載せない)。import は `ZnShaders.Core.*` だけ(それ以外は読み取り時に `ZFX0003`) |
| 〃 | 取り決めの中のランタイム専用の部分(Channel の書き口・Channel 番号・ランプと深度の資源番号)に触れない | それらは `zfx*` の名前(`zfxChannelWriter` / `zfxChannels` / `EffectChannel.zfxIndex` / `zfxBuffer` / `zfxDepthTexture` …)にし、本文で `zfx*`・`__*`(組み込み)・前処理指令を禁止する(`ZFX0002`)= 名前を合成して上の検査をすり抜けることもできない |
| **字句で検査** | 本文に `RW*` 資源・`ResourceDescriptorHeap` / `SamplerDescriptorHeap` / `DescriptorHandle`・`groupshared`・`Interlocked*`・`*MemoryBarrier*` が無い | コメントを除いた本文を走査(`ZFX0002`。シェーダを通さずに出る = スタック UI・`effect.apply --no-shader` でも見える) |
| **帰結** | Evaluate は保存状態を変えない / 外部へ書くのは Init・Update の `ctx.emit` だけ | Evaluate の Context に書き口が無く、書き口の型・欄は `zfx*` で作れない。骨格の関数は見えない。資源へ届く道は取り決めの中の読み取り専用のもの(ランプ・深度)と `ctx.emit` だけ |
| **検査を後から足すなら** | 取り決め側に新しい公開 API を足したときの見落とし | probe カーネルの DXIL を走査して UAV 書き込み・アトミックが無いことを見る(未着手。今は取り決めのレビューで担保) |
| **規約(保証しない)** | 無限ループをしない、NaN を作らない、計算量が妥当 | `effect.simulate` の検出+予算表示で運用 |

### 2-5. モジュールの形(E0 実装済み)

```slang
// Engine/Content/Effects/Modules/Update/Gravity.slang
[EffectModule("Zen.Gravity")]           // 安定 id(スタックはこれで参照する。ファイルの場所・名前を変えても壊れない)
[Menu("Forces/Gravity")]                // 追加メニューの位置(省略可)
[Writes("Velocity")]                    // 書く属性(読みも許す)。読むだけなら [Reads("A, B")]
struct Gravity : IUpdateModule
{
    [Param] float3 acceleration = float3(0.0, -9.8, 0.0);

    void update(inout Gravity_View p, UpdateContext ctx)
    {
        p.Velocity += acceleration * ctx.deltaTime;
    }
};

// Evaluate の View は表示用のコピー。書いた値は State に戻らない
[EffectModule("Zen.ColorOverLife")]
[Reads("Age, Lifetime")]
[Writes("Color")]
struct ColorOverLife : IEvaluateModule
{
    [Param] ColorRamp color;

    void evaluate(inout ColorOverLife_View p, EvaluateContext ctx)
    {
        p.Color *= color.eval(p.Age / max(p.Lifetime, 1e-6));
    }
};
```

- 取り決めは `Engine/Shaders/Private/ZnShaders/Effects/EffectModule.slang` の 1 ファイル(見出しの属性・乱数・ランプ・
  段階別 Context・インターフェース)。単位はメートル・秒、+Y が上。
- 見出しは **cook がテキストとして読む**(1 行 1 属性の固定文法。`EffectModuleParser`)。Slang 側にも同名の属性を宣言して
  あるので、モジュールファイルはそのまま Slang として正しい。独自属性は `[ParticleAttribute("Heat", "float")]`。
- `[Param]` の型: float〜float4 / int / uint / bool / `FloatRamp` / `ColorRamp`。既定値はリテラルだけ。
- **表示の印(2026-09-24)**: `[Param]` の前後に `[LinearColor]` を並べると、float3 / float4 を色見本 + 強さ(値 = 0..1 の色 × 強さ。
  1 を超える色は最大の成分を強さにして見せる)で編集する。名前はエンジンの `LinearColor`(リニア・1 を超えてよい)と同じ意味で、
  sRGB の `Color` と混同しないよう色の印はこれ 1 つ。値・生成コード・param blob は変わらない(Slang 側は `LinearColorAttribute` の
  宣言だけ)。知らない印・float3 / float4 以外への印・重複はエラー。Effect の Input は `EffectInput.Display`(TOML `display = "linear_color"`)。
  `ColorRamp` は印なしでグラデーション(`ColorGradientEditor`。色と不透明度のストップ ⇄ 制御点。ランプは線形補間だけなので
  ステップ補間は選べない)。標準モジュールでは `Zen.InitialColor.color` が `[LinearColor]`。
- **値の取り方は v0 で 3 種類**: 定数 / 乱数範囲(成分ごと。粒ごとに固定 = フレームで変わらない)/ Input。
  ランプは制御点をスタックに持ち、cook が 32 点に標本化する。**CurveAsset の参照は後続**(ランプの取り方として足す)。
- 標準モジュール(`Engine/Content/Effects/Modules`): Init = Lifetime / SphereLocation / ConeVelocity / InheritVelocity /
  InitialColor / InitialSize / InitialRotation、Update = Gravity / Drag / Turbulence / Integrate / CollideDepth、
  Evaluate = ColorOverLife / SizeOverLife / RotationRate / ScaleAlpha。
- 生成のしくみ: 使うモジュールのソースを `namespace zfx_mN { <View 型> #line 1 "<ファイル>" <本文> }` として 1 翻訳単位に
  並べる(ヘルパ関数の名前衝突を避け、診断をファイルの行へ戻す)。View は [Writes] = フィールド、[Reads] だけ = getter だけの
  property(書くと l-value エラー)。宣言していない属性は View に無い(member not found)。どちらも直し方のヒント付きで返す。

---

## 3. 実行方式

### 3-1. v0 は「状態を更新」方式の 1 本だけ

全 Part を同じ骨格で動かす。3 方式への自動振り分けは作らない(§3-3)。

per-Part 常駐バッファ(すべて RAW = ByteAddressBuffer。既知の制約):
- 属性 SoA(Birth + State。cook が決めたレイアウト)と、Display の SoA(フレームごとに上書き)
- alive リスト ×2(ping-pong)+ dead フリーリスト + stillborn 列 + カウンタ + spawner ごとの出生時刻の計画
- indirect dispatch / draw の引数

RenderGraph 上のパス列(1 つの Effect の compute を 1 本の連鎖として並べ、同期点を増やさない。
骨格 = `ZnShaders/Effects/EffectSimulation.slang`、ABI = `EffectDispatchConstants`):
1. **Spawn**(1 スレッド・固定カーネル): spawner 表(パラメータ領域の先頭。値の変更は再コンパイル不要)から、spawner ごとに
   **個数と出生時刻の計画**(最初の時刻・間隔・同時刻の個数)を決め、dead 数で抑えて Update / Init の indirect 引数を書く。
   出生時刻はフレーム [t0, t1) の中の本当の時刻: Rate / PerDistance は端数の繰り越しから(累積が整数に達する時刻)、
   Burst は発火時刻(周期がフレームより短ければ 1 フレームに複数回。回数は通し番号で状態に持つので、境界の丸めで二重にも
   欠けもしない)、FromChannel はフレームの頭。複数の spawner を併用しても互いの時刻に影響しない
2. **Update**(indirect): 現 alive 列を読み、Age を進めて寿命切れは dead へ返す → Update スタック → 生存者を次 alive 列へ詰める
3. **Init**(indirect): dead から確保 → 出生時刻を計画から引き、その時刻で変換を補間 → 骨格が UniqueId / BirthTime を入れ、
   Age = 0 で Init スタック → **出生からフレーム末までの残り時間だけ Update スタックを回す**(Age と運動をそろえる。
   例: 0.05 秒に 10m/s で生まれた粒は、フレーム末 0.1 秒に 0.5m 進んでいる)→ 次 alive 列へ足す。残り時間で寿命が尽きた粒は
   表示せず stillborn 列へ(Init の間は dead から取り出している最中なので、返すのは Finalize)。Update パスより後に置くので、
   生まれたフレームに Update を二重に受けない
4. **Finalize**(1 スレッド・固定カーネル): stillborn 列を dead へ返し、次 alive 列の数から Evaluate / Draw の引数を書く
5. **Evaluate**(indirect): Display を詰めた順(= instance id)に書く(v0 は compute。描画と属性スプレッドシートが同じ値を読む)
6. **Draw**(indirect): instanced(6 頂点 × 生存数)。ビルボードは頂点シェーダで展開

- カーネルはステージごとにスタックを**融合**する。属性は 1 回ロードしてローカル変数で持ち回り、最後に 1 回ストアする。
  大きな struct の配列を動的インデックスで引く形にはしない(水面 6.8ms の既知の罠)。
- Reset / Spawn / Finalize はモジュールに依存しないので全 Effect 共通(1 回コンパイルすれば使い回せる)。
- **v0 はインスタンスごとに dispatch する**(定数はインスタンス単位。Part ごとに Spawn / Update / Init / Finalize / Evaluate + 遷移パス)。同じ Part の複数インスタンスを 1 回にまとめるのは、
  インスタンス数が問題になってから(粒にインスタンス index を持たせる形で足す)。
- シミュレーション結果は揮発状態で、保存・シリアライズの対象外。

### 3-2. 描画(v0)

- **Renderer の配列(2026-09-27)**: Part が粒の生成とシミュレーションを持ち、Look 欄の **Renderer** はその粒(表示 SoA)を読んで
  描くだけ。同じ Part に Sprite を何個付けても粒の数・Update / Evaluate は増えない(Decima の Part に Camera Facing Billboard と
  Mesh が並ぶのと同じ構造)。
  - 表示 SoA は **全 Renderer の要求の和**(`EffectStandardAttributes.RendererAttributes(part)`。Position / Color / Size /
    SpriteRotation は常に、Velocity は速度方向の Sprite があるとき、SubUVIndex は格子のある Renderer があるとき。無効な Renderer は
    数えない)。Evaluate は 1 回だけ書き、各 Renderer はその中から自分の分を読む。
  - Renderer ごとの設定: Kind(Sprite)/ Enabled / Material / Facing / SoftFade / SubUV の格子 / **SizeScale**(表示属性 Size に掛ける。
    同じ粒を小さな芯 + 大きな光芒で描く)。コマ番号(SubUVIndex)は粒の属性なので共有、格子の大きさは Renderer の設定。
  - **並び = 描画順**: 同じ粒を描く半透明どうしの前後は不定になるので、Look 欄の並び(上が先)を描画順にする(ランタイムは同じ深度の
    draw を安定 ID の昇順 = Renderer の並びで出す)。
  - **1 つ以上**: 最後の Renderer は消せない(描かないなら無効にする。無効でもシミュレーションと Channel への出力は続く)。
  - product: `EffectProductPart` は表示 SoA の配置だけ(見た目の欄は無い)、見た目は `EffectProduct::renderers`
    (`EffectProductRenderer` = part 番号 + 設定。並び = 描画順。無効は cook が落とす)。マテリアルの Hard import は Renderer ごと。
    ランタイムは `EffectRendererDesc` / `EffectFeature::SetRendererMaterial(rendererIndex)`、Renderer ごとに 1 draw。
  - 旧データ: `EffectPart.Look`(Renderer が 1 つだった時代)は `LegacyReadOnly` で読み、`EnsureShape` が Renderers へ移す。
    TOML の `[parts.look]` も 1 つの `[[parts.renderers]]` として読む(書くのは新形式だけ)。cook 産物は版が上がる = 再 cook。
  - **Mesh Renderer(段階 C・2026-09-27)**: Kind = Mesh。粒ごとに StaticMesh を 1 つ置く(破片・弾)。設定 = Mesh(Hard 参照 =
    Effect と一緒にロード)/ Orientation(Velocity = メッシュの +Y を速度へ・World = 軸のまま・Camera = +Z をカメラへ。回転
    (SpriteRotation)は前方向まわりのロール)/ SizeScale(一様スケール = Size.x × これ)/ Material(全サブメッシュ共通。無ければ
    組み込み = 粒の色 × 半球の陰影)/ SoftFade。3 成分のスケール属性は持たない(必要になったら Display 属性で足す)。
    - 描画: `Passes/EffectMesh.slang` の VsEffectMesh(bindless 頂点 pull・indexed)。署名は Sprite と同じ `EffectParticleVsOut` なので
      マテリアルの粒用 PS(PsMaterialParticle)がそのまま組める = `MaterialVertexPath::ParticleMesh`(cull Back)。push 定数は Sprite と
      同じ b0 に `gMeshVertexBuffer` を足したもの。1 Part あたり有効な Mesh Renderer は **4 つまで**(ZFX0011): Finalize が
      indexed draw の引数(`EFFECT_ARGS_MESH_DRAW` + 枠 × 8 語。引数バッファ 48 語)を枠ごとに alive と組で書き、cook が `drawSlot` を振る。
      Renderer ごとに `DrawIndexedIndirect`(DrawPacket に index buffer を載せる = 今回足した)。binder は `ResolveMesh` で GPU 実体を
      `EffectFeature::SetRendererMesh` へ(未ロードは Ready で入れ直す。無効 / 未解決は描かない)。
    - 実機(2026-09-27): スタンドアロン(`asset.registerdir` + `preview.effectfile`)で Sponza のサブメッシュを煙の粒に置いて描画。
  - **Ribbon Renderer(2026-09-27)**: Kind = Ribbon。Part の粒を **RibbonId(uint 属性)ごとに出生順(UniqueId)で結ぶ帯**
    (トレイル・ビーム)。RibbonId を書く module が無ければ Part 全体で 1 本(発生源の軌跡)。設定 = SizeScale(幅 = Size.x × これ)/
    RibbonUvTiles(帯 1 本あたりの u の繰り返し)/ Material / SoftFade / Lit。板はカメラを向き、つなぎ目は前後の区間の方向を平均する。
    - 仕組み: Evaluate の後に **並べ替えの固定カーネル**(`CsEffectRibbonSort`。1 グループ 1024 スレッドの bitonic ソート、鍵 =
      RibbonId << 32 | UniqueId)が alive 列を並べ、Part の **ribbon バッファ**(ヘッダ 16B + 粒ごと uint4(表示番号, 次が同じ帯か,
      帯の中の番号, 帯の粒数))と draw 引数(6 頂点 × (alive − 1) 区間。`EFFECT_ARGS_RIBBON_DRAW`。引数バッファ 52 語)を書く。
      `VsEffectRibbon` は区間 = instance で隣り合う 2 粒を結び、別の帯へまたぐ区間は退化させる。
    - 制約: **Ribbon のある Part の capacity は 2048 まで**(ZFX0012。1 グループで並べ替える)。並べ替えが読む保存属性の位置は product
      の `storedUniqueId` / `storedRibbonId`。マテリアルは `MaterialVertexPath::ParticleRibbon`(cull None)。
  - **WaterDisplacement Renderer(2026-09-29)**: Kind = WaterDisplacement(TOML `kind = "water"`・`profile = "bump" | "ring"`・
    `amplitude` m・`foam`)。粒を画面ではなく水面変位バッファ(カメラ中心の世界 XZ の窓・R16G16F = 高さ・泡)へ加算で描き、川の水面の高さと法線・泡を動かす
    = 波紋・航跡(GDC 2023 Photon Water の displacement particles)。半径 = Size.x × SizeScale / 2、振幅 = Color.a × amplitude。
    マテリアル・ソート・ライティングは使わない。詳細 = River.md §11。
  - **ライティングを受ける粒(2026-09-27・Renderer.Lighting)**: どの Kind でも `Lighting` = **PerParticle / PerPixel** を選ぶと、粒の色を
    **反射率**として太陽(CSM + 雲影)+ 環境光(GI ボリューム → 空 SH)+ ローカルライト(クラスタ。影なし)の拡散(wrap 付き Lambert / π)で照らし、シーンの
    放射輝度で書く(共通関数 `ZnShaders.Shading.ForwardLighting` の `ForwardDiffuseIrradiance`)。鏡面は持たない。
    - **PerParticle(煙の既定に推奨)**: Evaluate の後の固定カーネル `CsEffectLightParticles` が粒の中心 1 点で照明を計算し、表示属性
      **LitColor**(= Color × 放射照度。Part に PerParticle の Renderer があるときだけ表示 SoA に載る)へ書く。描画は LitColor を
      シーンの放射輝度としてそのまま使う(`gLit = 1`)。法線はカメラ向き。画面外の粒はクラスタを引かず全灯を回す。粒数分のコスト。
      資源は EffectNode が `GatherTranslucentLightingInputs` で集め、`EffectFeature::AddSimulationPasses` に渡す。
    - **PerPixel**: 画素ごと(`gLit = 2`)。Sprite は「球の法線」(板の中心が手前へ膨らむ)、Mesh は面の法線、Ribbon はカメラ向き。
      重なりの多い粒では重い。マテリアルの粒用 PS でも同じ(baseColor をアルベドに。emissive はそのまま。Particle Color ノードには
      unlit = 表示基準の色 / PerParticle = 照明済みの色 / PerPixel = 反射率が入る)。
    - 資源: 半透明パス定数(b2)に遅延ライティングと同じ `LightingPassConstants` を**ネスト**(水・霧と同じ形)。`TranslucentNode` が
      ShadowMaps / LightInputs / ClusterGrid / CloudShadow / SunTransmittance を Optional で読み、`TranslucentLightingInputs` で
      `TranslucentPass` に渡す(無ければ無効 index = その項が落ちる)。unlit の粒は従来どおり表示基準(露出で割り戻す)。
    - **半透明メッシュも lit(2026-09-27)**: マテリアル cook の forward PS は `MeshMaterialForwardLitPixelStage`
      (`ZnShaders.Shading.ForwardTranslucent`)= 同じ拡散照明で baseColor を照らす(emissive はそのまま。鏡面 / 屈折は後続)。
      テンプレートは cook のスタンプに入るので、開いた資産は自動で再 cook される。既定の forward PS(マゼンタ)は unlit のまま。
  - **粒の奥行きソート(2026-09-27)**: Renderer の `SortByDepth`(既定 on。Sprite / Mesh。TOML は切るときだけ `sort = false`。
    加算合成だけの Renderer は切ってよい)。Part に 1 つでもあれば、Evaluate の後に表示順の粒を **視線方向の奥行きで遠い順** に並べた
    `uint2(鍵, 表示番号)` を Part の sort バッファに作り、描画は instance id → 表示番号を引く(`EffectDrawIndex`)。**表示 SoA は並べ替えない**
    (属性スプレッドシート・Ribbon・粒ごとの照明は表示順のまま)。
    - GPU bitonic: 鍵 = `~asuint(clip w)`(死んでいる枠は最大値 = 末尾)→ 2048 要素のブロック内を groupshared で完全ソート →
      比較距離 ≥ 2048 の段だけ大域パス、それ未満はブロック内でまとめる。要素数 = capacity を 2 の冪に切り上げ(最小 2048)。
      パス数 = 1024 粒 2 本 / 8192 粒 7 本 / 65536 粒 26 本。
    - 並べる基準は **シミュレーションしたビュー**(1 フレーム 1 回)。複数ビューで同じ Effect を見ると 2 つ目以降は基準がずれる。
      Pause 中は並べ直さない(カメラを回すと前後が古いまま)。
    - 検証: スナップショットに並びも読み戻し、`[preview.effectsnapshot] … sorted=N inversions=0 badIndices=0`(鍵が非減少 +
      表示番号が 0..alive-1 の置換)をログへ出す。実機: 8192 容量 4820 粒(大域の段あり)・1024 容量 138 粒でどちらも 0。
  - **後続**: Mesh の 3 成分スケール、Ribbon の親子追従(§4 の注記)、Effect をまたぐ前後(Effect 単位の bounds 中心で並ぶだけ)。
- **組み込みの丸いスプライト**(Renderer に Material が無いとき): `Passes/EffectSprite.slang` の PsEffectSprite。向き = カメラ正対 /
  速度方向、色・サイズ・回転は表示値から、露出で割り戻し、ソフトフェード。
- **マテリアル(2026-09-24 実装)**: Renderer.Material(Translucent / Additive。`HardAssetId<MaterialAsset>` = Effect と一緒にロード)。
  - VS は 1 本(`VsEffectSprite`。表示 SoA から板を展開し、マテリアル用の欄 uv0 / positionWS / normalWS / tangentWS と粒の色を出す)。
    b0・署名・ソフトフェード・露出の補助は `ZnShaders/Effects/EffectSprite.slang`。
  - PS はマテリアルごとに cook する `PsMaterialParticle`(`EffectParticleMaterialPixelStage<M>`。粒の b0 でパラメータを読み、
    evalSurface の前に粒の色を詰める)。Translucent / Additive のマテリアルは forward PS に加えてこれも焼く
    (`MaterialProduct::particleShaderChunk`。失敗は cook の警告 = メッシュ用には使える)。ランタイムは
    `MaterialVertexPath::ParticleSprite`(cull None・他は TranslucentForward と同じ)の PSO をマテリアルの解決時に作る。
  - マテリアルグラフの **Particle Color ノード**(Color / Alpha / RGBA)が粒の色を読む(露出で割り戻した値 = 表示基準)。
    粒以外の段では白なので、同じマテリアルをメッシュに貼っても色は変わらない。
  - binder は Renderer のマテリアルを解決して `EffectFeature::SetRendererMaterial` で PSO とパラメータ位置を入れる(シミュレーションは
    作り直さない。未ロード・粒用 PS の無いマテリアル・Opaque は組み込みスプライトで描く)。
  - マテリアルの **Composite After DOF**(TranslucencyPass.md §10。2026-11-05)が立っていれば、その Renderer の粒は `TranslucentAfterDof` リストへ
    unjittered の b1 で出し、別の層に描かれて DOF / モーションブラーの後に合成される(背景の深度・速度でボケたり流れたりしない)。
    組み込みスプライトは常に DOF 前。
- **SubUV フリップブック(2026-09-24 実装)**: Renderer.SubUVColumns × SubUVRows(1×1 = しない)。格子があると表示属性
  `SubUVIndex` を表示 SoA に載せ、VS がコマ番号(小数は切り捨て)のセルへ uv0 を写す。コマは標準モジュール
  `Zen.SubUVAnimation`(寿命に沿って frameCount コマを cycles 周)で進める。**コマ間のブレンドは未実装**(2 回サンプルが要るので
  マテリアル側の対応と一緒に)。
- 実機確認: Particle Color × コマ番号で色を変えるデバッグ用 Additive マテリアル + SubUV 4×2 で、粒 1 つに丸 1 つ(セルへの
  写し方が正しい)・年齢で色が変わる(コマが進む)ことをスタンドアロンのプレビューで確認。
- 半透明パスへの接続は DrawIndirect packet + 描画前の状態遷移パス(TranslucencyPass.md §6)。粒ごとのソートは行わない。

### 3-3. 後から入れる最適化(v0 の計測後)

**A. 実行方式の自動選択**(内部の区別。ユーザーには Part の印とその理由として見せる)

| 方式 | 保存するもの | 例 |
|---|---|---|
| 時刻から再計算 | 粒ごとの保存なし(生成規則と seed のみ) | 固定位置から規則的に出る装飾 |
| 出生情報から再計算 | Birth のみ | 動く物体が残す煙、着弾の火花 |
| 状態を更新 | Birth + State | 衝突する破片、積分が必要な運動 |

- 判定材料は **Update の有無だけでなく、Spawn の方式(FromChannel や移動する発生源は出生情報が要る)、Input の取り込み方、
  参照する情報、描画方式**を含める。
- 「再計算できる」と「頂点シェーダで計算するのが速い」は別のこと。重い Evaluate は compute で 1 回評価して描画と共有する。
- この最適化で汎用モジュールが Niagara Lightweight 並みに軽くなるかは仮説。v0 の計測で確かめる。

**B. 構造変更の反映を速くする経路**
- 反映時間は要件にする。ただし実現方法は計測してから決める。**「既存モジュールの並べ替え/有効化」と
  「Slang の新規編集」は待ち時間の原因が違う**ので、別々に計測して評価する。
- 手順: パラメータ変更は再コンパイルしない(v0 から)→ 構造変更はキャッシュ+バックグラウンドコンパイル(v0 から)→
  代表的なエフェクトで計測 → 目標に届かない部分にだけ、モジュールごとに個別 dispatch する経路を足す。
  その経路を足すときは、融合経路と結果が一致することのテストを同時に入れる。

**C. 保存属性の最小化**(Evaluate からしか読まれない Birth の再計算化など)。

---

## 4. Channel(イベントとまとめ spawn の統一)

書く側: Init/Update の `ctx.emit(channel, payload)`、ゲーム(C#)の `channel.Write(...)`。
読む側: Spawn 欄の `FromChannel` で、payload から粒を生む。
死亡時の子 spawn、着弾 N 発を 1 Effect で処理、粒がエミッタになる、はすべてこれで表す。

**意味論(v0 の固定仕様)**
- **配信**: GPU が書いたイベントは**次フレーム**に配信する。同じフレーム内での連鎖は、必要なケースが出るまで作らない。
- **読む側**: 各読み手が**全件を**それぞれ読む(取り合わない)。
- **容量**: Channel ごとに固定。超えた分は捨て、**超過件数をエディタと stats に表示**する。
- **世代**: ランタイムがイベントの**共通メタデータ**として世代番号を付ける(payload ではない。モジュールに管理させると引き継ぎ忘れが起きる)。
  ゲームから新しく書いたイベントは世代 0。世代 g のイベントから生まれた粒は隠し Birth 属性として g を持ち、
  その粒が出すイベントは自動で g+1 になる。上限(既定 4)を超えたものは捨てて件数を数える。
  **容量が「量」を、世代が「連鎖の深さ」を制限する**という役割分担。
- Effect 内だけで使う Channel は Effect にインラインで定義する。Effect をまたぐ Channel は payload の型定義を持つアセット
  (`Zen.EffectChannel`)にする(E3)。

**実装(Effect 内・2026-09-23)**
- payload は v0 では固定の `EffectEvent`(位置・速度・法線・色・値。64B)。任意の型は Effect をまたぐ Channel(E3)で入れる
  (汎用モジュールが Effect ごとの型を知らずに書けるようにするため)。
- 書く: モジュールの `[Param] EffectChannel ch;` をスタックで Channel 名に結び付け、Init / Update で `ctx.emit(ch, e)`。
  結び付けていなければ何もしない。`EvaluateContext` には emit が無い(純粋性)。例: `Zen.CollideDepth` の `hitChannel`
  (`hitMinSpeed` より速い衝突だけ)。
- 読む: Spawn 欄 `FromChannel`(前フレームのイベント 1 件につき Count 個)。Init では `ctx.fromEvent` / `ctx.sourceEvent`
  (`Zen.EventLocation` / `Zen.EventVelocity`)。Spawn は spawner ごとの範囲を list buffer に書き、Init が粒 → spawner → イベントを逆引きする。
- 容量と世代の上限は Effect で共通(`ChannelCapacity` 既定 256 / `MaxGeneration` 既定 4)。Channel バッファは
  Effect インスタンスごとに 1 本(全 Channel × 二重バッファ)で、フレームの頭に書く側を空にする(`CsEffectChannelBegin`)。
  超過件数と世代の打ち切り件数は各領域のヘッダに数える。表示はエディタのプレビュー下の指標(§6。E2 実装済み)。
- 世代: FromChannel で生まれる Part だけが隠し属性 `zfxGeneration` を持つ(自前の spawner だけの Part は 0 固定)。
- `playing = false` で止まるのは自前の spawner だけで、イベントから生まれる粒は止めない。
- 実機: `FX_Debris`(debris プリセット)で、破片が床にぶつかった位置から子の火花が出るのを目視(Sponza)。

**Channel では解かないもの**: 「子が親の粒に追従し続ける」(トレイル、接続されたリボン)。親の識別・生存確認・寿命の扱いが
要るので、別の機能として後で設計する。

---

## 5. コンパイルと cook(C#: `ZenEditor.Effect`)

- **キャッシュと再 cook の判定(2026-09-23 レビュー後)**: シェーダのプロセス内キャッシュのキーと `EffectCooker.CacheStamp` は、
  生成ソースに加えて**検索パス(Engine/Shaders/Private)配下の .slang 一式の内容**とコンパイラ自身の内容を含む
  (`EffectSourceStamp`。推移的な import を辿る代わりの保守的な判定。ファイルごとのハッシュは (時刻, サイズ) で覚えて
  変わったものだけ読み直す。時刻だけでは判定しない)。CacheStamp はエディタが動いている間も毎回求める。
- **コンパイラの期限と取り消し**: 出力の読み取りと終了待ちを並べ、終了待ちに期限(既定 120 秒)と取り消しを掛ける。
  期限切れ・取り消しはプロセスツリーごと止める(出力を開いたままの子が残っても待ち続けない)。

E0 で実装済みなのは**コンパイル(検査とカーネル生成)まで**。ZPRB product への書き出し(EffectCooker)は、ランタイムの
読み手と同時に E1 で足す(product の形はランタイムが決まってから固める)。

`EffectCompiler.Compile(asset)`(Part ごと):
1. `EffectModuleLibrary` がモジュールの見出しを読む(エンジン標準 + 追加ディレクトリ)。スタックは id で参照する。
2. `EffectPartAnalyzer`: モジュールの解決 → パラメータの値の取り方と配置 → 属性の分類(§2-2)と SoA レイアウト
   (属性ごとに 16B 境界・capacity 込み)→ パラメータ領域の初期内容(spawner 表 + 定数 + 乱数範囲 + ランプ標本)。
   ここで見つけるもの: 未定義の属性・骨格が管理する属性(Age / BirthTime / UniqueId)への書き込み・型の食い違い・
   見つからないモジュール・Input の型違い・Update が「Evaluate しか書かない属性」を読んでいる(警告)。
3. `EffectCodeGenerator`: Update / Init / Evaluate を 1 翻訳単位として生成(§2-5 末尾)。
   **パラメータの値はソースに焼かない**(値の変更は ParamBlob だけが変わる = 再コンパイル不要。テストで保証)。
4. `EffectShaderCompiler`: Zen-ShaderCompiler をエントリごとに並列で呼ぶ(同一プロセス内キャッシュ。キーは
   ソース + 取り決め側 .slang の更新時刻)。
5. 機械検査: リフレクションのグローバル引数が骨格の `gEffect` 以外にあれば `ZFX0001`(宣言したモジュールと行を特定)。
6. 診断は `#line` によりモジュールファイル:行と、スタック上の Part / モジュールインスタンスへ戻す。

モジュールは id(`[EffectModule("…")]`)で参照する(ファイルの場所・名前に依存しない)。
当初案の「.slang をソースアセットにして AssetId を持たせる」はやめた: id の方が AI にも人間にも読め、改名にも同じだけ強い。

**計測(2026-09-23、火花 1 Part)**: `zen effect compile` はコールドのプロセスで約 1.5 秒(CLI 起動約 0.35 秒 +
シェーダ 6 本の並列コンパイル約 1.15 秒)。`--no-shader`(解析と生成だけ)は約 0.36 秒。
エディタ常駐時はプロセス起動と固定カーネルの分が消える。§3-3 B の判断はこの値を基準にする。

---

## 6. エディタ(ZenEditor.EffectEditor)

**E2 実装済み(2026-09-23)**。編集モデルは UI に依存しない `ZenEditor.Effect/Editing/EffectDocument`(1 操作 / 1 ジェスチャ =
Undo 1 件。前後の全体スナップショット。同一判定は TOML テキスト)。タブは `ZenEditor.EffectEditor`(`IEditorTabDocument`)。

- **左 = スタック**: 先頭の「Effect」行(Inputs / Channels / bounds)と、Part ごとに
  Spawn / **On birth**(Init)/ **Every frame**(Update)/ **Display**(Evaluate)/ Look(Renderer の行。「+」で Sprite を足す・
  チェックで有効 / 無効・▲▼ = 描画順・最後の 1 つは消えない)の欄。欄の名前は「いつ動くか」で書き、
  段階の区別そのものは内部で正確に持つ(画面は簡潔に)。見つからないモジュールは「Unknown modules」欄へ出す。
  欄の「+」はその段階のモジュールだけを Menu のパスで入れ子に出す。有効 / 無効のチェック、▲▼(同じ欄の中の順 = 実行順)、
  Part の複製・削除。診断の付いた行に赤 / 黄の印。
  **1 列のインスペクター(2026-09-25)**: モジュール行は開閉でき(既定 = 開く。▾ / ▸、⊞ / ⊟ ですべて)、`[Param]` ごとの編集子を
  行の中に並べる(値の出どころ = 定数 / 乱数範囲 / Input(Birth / Current)、ランプ、Channel。上書きが無ければ既定値を薄く表示し、
  触ると上書きが作られる。↺ で既定へ)。検索欄でモジュール名・Menu・パラメータ名を絞り込む(該当の Part と欄だけを出す)。
  スタックは仮想化されている(画面外の行は部品を作らない)。
  **パラメータ 1 つ = 1 行**(名前 | 値 | ⋯ | ↺。名前の列は全モジュールで同じ幅)。値の出どころ(定数 / 乱数範囲 / Input の選択)・
  Input の取り込み方・リセットは「⋯」のメニューにしまう。Input に結び付くと値の列に札(「→ Strength (Current)」)、乱数範囲は
  「min – max」を同じ行に並べ(入らなければ折り返す)、bool は値の列のチェック。型名はツールチップ、既定値のままなら名前を薄く。
  ランプは要約ボタン(「3 keys ▸」)で、押すと行の下に編集子(ColorRamp = グラデーション + 制御点)が開く。
- **値の欄は共通の詳細パネルの部品**: モジュールのパラメータ(定数 / 乱数範囲の下限と上限)、Effect の Input の既定値、参照の
  Input の定数と配置を、`EffectEditor/Properties` のアダプタで `PropertyHandle` として見せ、部品は `IPropertyEditorRegistry.Create`
  が作る(`EffectPropertyPresenter`。他のエディタと同じ NumericBox / VectorBox / チェック / 色見本)。型の写し =
  float / int / uint(ClampMin 0)/ bool / float2〜4 = `Vector2f`〜`Vector4f`、`[LinearColor]`(と Input の Display)= `LinearColor`
  (meta HDR = 色見本 + 強さ。値 = 0..1 の色 × 強さ。float3 は NoAlpha)。共通パネルの LinearColor 部品に HDR の強さを足し、
  `Vector4f` を VectorBox に登録した(他のエディタでも使える)。Undo は `EffectDocumentHistory`(`IUndoRedo` の橋渡し: 適用だけ・
  ライブ編集 = Document のジェスチャ)で Document の 1 操作 / 1 ジェスチャ = 1 件のまま。`ColorRamp` = `ColorGradientEditor`
  (つまみのドラッグ = Undo 1 件)。Undo / テキスト適用は中身をクローンへ差し替えるので、行の構成キーにオブジェクトの同一性を
  含めて行を作り直す(古いオブジェクトを掴まない)。
- **右 = 詳細(上)/ 診断・テキスト(下のタブ)**: 選んだ行の詳細(Effect / Part / Renderer / Spawner / 参照。モジュールは読み書きする
  属性だけで、編集はスタック。id とファイル(エンジンからの相対)はスタックの名前のツールチップ)。**詳細はレベルの Details と同じ共通の `DetailPanel`(2026-09-26)**:
  `EffectDetailSpecs` が詳細 VM をクラス(`Effect.Root` / `Effect.Part` / …)・フィールド・値の入れ物(`EffectDetailTarget`)へ写し、
  型の決まった欄に収まらない行(Input の表と追加・Channel の一覧と追加・マテリアル / 参照先のピッカー・参照の Input の結び付け・
  Detach)は `EffectDetailCustomizations`(`IDetailCustomizationRegistry`)が足す。Undo はスタックと同じ `EffectDocumentHistory`。
  フィールドの集合(ShapeKey)が変わったときだけ組み直し、値だけなら `RefreshValues`。変更マーク(既定との比較)は出さない。
  テキストタブは TOML(`effect.dump` と同じ形)を編集して Apply = Undo 1 件で丸ごと置き換える(AI の書いたテキストを取り込む口)。
  診断は編集ごとに軽い検査(シェーダを通さない。250ms まとめ)、▶ / F7 でシェーダの実コンパイルまで。ダブルクリックで該当の行へ。
- **中央 = プレビュー**: ランタイムのプレビューセッション(第 2 窓)を埋め込む(`AssetPreviewService.OpenEmbedded`、
  型 = `Zen.Effect`)。ランタイム側は `EffectPreviewController`(原点に Effect 1 つ + 足元 y=0 の床。床は手続き生成の平面で
  既定のチェッカー材質 = 1 マス 1m。開いて 1 秒後に実測の広がりへカメラを 1 回寄せる)。操作 = Restart / Loop(粒が全部消えて
  1 秒で流し直す)/ Floor / Move(発生源を半径 1.5m の円で 90°/秒 動かす = 移動距離で生む spawner・煙の尾の確認)/ Live。
  - **Live**: 保存しなくても編集がプレビューに映る。軽い検査でエラーが無ければメモリ上の中身を一時ディレクトリへ cook
    (`EffectCooker.CookToFile`。DXIL は隣の `cas/`)し、同じ AssetId のパスとしてランタイムへ登録し直す(ランタイムが evict →
    読み直し → `NotifyAssetReloaded` → プレビューが流し直す)。値だけの編集はシェーダのプロセス内キャッシュに当たる。
    タブを閉じる / Live を切ると、保存済みの cook 結果の登録へ戻す(`SceneSync.NotifyAssetSaved`)。
    寿命: cook はバックグラウンドなので、終わったときに閉じている・Live が切れている・中身が先へ進んでいることがある。
    登録は「閉じていない・Live・cook した中身が最新(変更の世代が同じ)」のときだけで、閉じる / Live を切ると進行中の
    cook を取り消す(コンパイラのプロセスも止める)= 保存済みへ戻した後に古い一時登録が追いかけて届くことはない。
    **まだ無いもの**: 流し直さずに値だけ変える編集(今の Live は cook 産物を登録し直すのでプレビューが最初から流れる。
    値だけの変更はパラメータ領域の書き換えで済むので、ランタイムへ直接送る口を別に作る)。
    レベルに置いた同じ Effect も一時的に編集中の中身で動く(見ながら調整できる。意図どおり)。
- **指標(プレビューの下)**: ランタイム → エディタ `EffectPreviewStatsMsg`(約 4 回 / 秒)。Part ごとに 生存数 / 容量(棒)・
  生まれる速さ・流し直してからの最大・GPU メモリ(粒 + 表示 + リストのバッファ。軽い検査の配置から計算)、問題
  (NaN / 容量に達した / 資産の bounds をはみ出した)。Channel ごとに 書き込み / 溢れ / 世代の打ち切り。
  状態はエディタ → ランタイム `SetEffectPreviewStateMsg`(宣言的全量。Open より先に届いたらランタイムが保留して Open で適用し、
  エディタは `SessionOpenSent` のたびに送り直す)。
- **属性スプレッドシート(2026-09-26)**: プレビューの粒を「粒 = 行 / 属性の成分 = 列」の表で見る(映画用 FX ツールの
  Geometry Spreadsheet に当たる。NaN・誰も書いていない属性・値の範囲をその場で確かめる口)。操作 = プレビューの **Pause**
  (シミュレーションを止める = 描画は最後の状態のまま・止めた瞬間を読む)/ **Particles**(表を出す = 出した瞬間を読む)/
  **Capture**(今を読む)。表はプレビューの下(ネイティブ窓に重ねない。上端のつまみで高さ)、Part を選び、列見出しで数値順に
  並べる(NaN / Inf は先頭)。上限 4096 行。
  - ランタイム: `EffectFeature::SetSimulationPaused`(止めている間は時刻・乱数のフレーム番号・発生源の移動も止める = 再開すると
    続きから)/ `RequestSnapshot` → リスト・保存属性 SoA・表示 SoA をそのまま読み戻しバッファへ(止めている間も。
    MaxFramesInFlight 後に `TakeSnapshots`)。Renderer は属性の意味を知らない。
  - IPC: `SetEffectPreviewStateMsg` に `paused` と `snapshotSeq`(進めると 1 回読み戻す)。返り = `EffectPreviewSnapshotMsg`
    (Part ごとの寸法 + alive 列の slot + 生バイト。1 フレーム 16MB に収まらない Part は omitted)。
  - エディタ: `ZenEditor.Effect/Inspect/EffectParticleSheetBuilder` が軽い検査の解析結果(cook と同じ配置)で読む:
    保存属性 = `StoredOffset + slot × 要素サイズ`、表示属性 = `DisplayOffset + 表示順 × 要素サイズ`(保存もしている属性の表示値は
    「Name (display)」の別列)。容量・バッファの大きさが解析結果と違う = プレビューが別の版を流している → 読まずに
    「Live を入れる(か保存)して読み直す」を出す。
  - Operations: `zen effect particles <assetPath> [--part N] [--rows N] [--pause|--resume]`(表と同じ中身を返す)。
    スタンドアロン: `preview.effectstate <restart> <loop> <floor> [move] [paused]` + `preview.effectsnapshot`(要約をログへ)。
  - 実機確認(2026-09-26): 実エディタで FX_Smoke を開き `effect particles --pause` = 13 粒・BirthTime + Age = 表示時刻(16 + 2.954 =
    18.954s)で一致、止めたままの 2 回目は同じ step。スタンドアロンでも止めた後は指標が止まり、読み戻しが届く。
- **Hide / Solo(段階 B・2026-09-27)**: Part / 参照の行の「◉」(Hide)と「S」(Solo)。**保存されない作業状態**(`EffectPreviewVisibility`)で、
  描画だけを絞る = シミュレーションと Channel への出力は続き、表示を整理しても別の Part の挙動は変わらない。Part の有効 / 無効
  (保存される)とは別。参照の Hide はそこから展開した Part 全部に効く。エディタは cook 産物の Part 番号ごとの印(1 = 隠す)を
  `SetEffectPreviewStateMsg.hiddenParts` で送り、ランタイムは `EffectFeature::SetHiddenParts`(そのシーンの全インスタンス)で
  Renderer の draw を出さない。番号は軽い検査の結果(`PartOwners`)で作り、Part が増減したら送り直す。スタンドアロン:
  `preview.effectstate … [paused] [hiddenPartsBits]`。実機(2026-09-27): bit0 で Part 0 を隠すと粒が消え、指標は動き続ける。
  Operations からは切り替えられない(UI だけ。必要になったら `effect.preview-visibility` を足す)。
- スタンドアロン検証用のコンソール: `preview.effectfile <cooked>` / `preview.effectstate <restartSeq> <loop> <floor> [move]` /
  `preview.effectstats 1`(指標をログへ)/ `preview.screenshot <name>`(プレビュー窓の PNG。`UiRenderer::RequestScreenshot` に
  窓の指定を足した)。ログは `Zen.log` を別のランタイム(エディタの埋め込み)が掴んでいれば `Zen-2.log` … へ書く。
- **まだ無いもの**: GPU 時間(Effect 単位の計測)、表の粒をプレビューで強調する(行を選ぶと粒に印)、1 フレームずつ進める、
  「計測して bounds を設定」ボタン、FloatRamp の CurveEditor での編集(今は制御点の数値)、
  モジュールの `[Range]` / 列挙 / `[ShowIf]` / `[Position]`(アダプタが meta に写せば共通の部品がそのまま使う)、
  モジュールを開く / `.slang` 保存での自動再読み込み(今はタブを開き直すと読み直す)、時刻のスクラブ、反映時間の計測。

### Operations(CLI/MCP)— AI と自動検証の入口
- `effect.compile`: 診断を JSON で返す(ファイル・行・スタック上の位置)
- `effect.simulate <asset> [--frames N] [--dt s] [--level /Game/…] [--out json]`(**実装済み・2026-09-23**):
  cook → ランタイム(Zen-Entry)を画面外のウィンドウで起動(`--embedded --noeditorlink`)→ Effect をワールド原点に置いて
  固定 dt で N フレーム回す → GPU から読み戻した統計を集計して返す。見るもの = Part ごとの生存数(最大・最後)・生まれた総数・
  NaN / Inf の粒・容量に達したフレーム数・実測 bounds(Effect ローカル)、Channel の書き込み・容量超過・世代打ち切り。
  診断は直し方付き(例: 固定 bounds を越えたら、実測に 10% 足した BoundsMin / BoundsMax を提案)。レベル無しでは深度が無いので
  深度衝突とそのイベントは起きない(`--level` で確かめる。レベル無しで生まれない FromChannel の Part は Info で説明する)。
  仕組み: `EffectFeature::SetStatsEnabled` / `CollectStats`(list ヘッダ・表示位置・Channel ヘッダを MaxFramesInFlight の
  読み戻しリングへコピー。描画用の状態遷移より前に積む)→ ランタイムの `effect.record <json>`(終了時に書き出す)→
  `EffectSimulationReport`(ZenEditor.Effect/Simulate)。固定 dt は CVar `r.Effect.FixedDeltaTime`。
  実行時間の目安: 240 フレームで 1 回 約 6 秒(ランタイムの起動込み)。
- `effect.dump <asset> [--out file]` / `effect.apply <asset> <toml> [--no-shader] [--force]`(**実装済み・2026-09-23**):
  Effect ⇔ TOML(`ZenEditor.Effect/Text/EffectToml`)。資産本体はバイナリ + ロックのまま、AI と人間はテキストで読み書きする。
  apply は中身を丸ごと置き換え(AssetId は保つ)、書く前に effect.compile と同じ検査をしてエラーがあれば書かない(`--force` で書く)。
  パラメータの形: 数値 / 配列 / bool = 定数、`{ range = [lo, hi] }` / `{ min = […], max = […] }` = 乱数範囲、
  `{ input = "名前", capture = "birth"|"current" }`、`{ channel = "名前" }`、`{ ramp = [[t, 値…], …] }`。
  Part / 行 / spawner の `id`(Guid)は乱数の salt なので dump の値を残す(省くと新しい Guid)。float は最短の 10 進表記で書く。
  往復テスト: 再度書いたテキストの一致 + cook に入る param blob と生成ソースのバイト一致(`EffectTomlTests`)。
- `effect.capture --time T`: 画像 1 枚(未着手。プレビューの `preview.screenshot` はスタンドアロン検証用)
- **動いているエディタに対する口(2026-09-24)**: 開いている Effect のドキュメントは `IEffectDocumentRegistry`(ZenEditor.Effect。
  DI のシングルトン・AssetId ごとに 1 つ)が持ち、エディタのタブ(VM)はそこから受け取って表示するだけ(自分では作らない)。
  プレビューの状態(セッション番号・Live の登録回数と最後の結果・最新の指標)は `EffectPreviewRegistry`(ZenEditor.EffectEditor)が持ち、
  プレビューのセッションが書く。Operations はこの 2 つだけを見る(View / タブ窓から VM を探さない)。
  - `zen assets open <asset>`: コンテンツブラウザのダブルクリックと同じ経路(IAssetEditorService)で開く(汎用)。
  - `zen effect edit <asset> <toml>`: 開いているドキュメントへ TOML を適用(Text タブの Apply と同じ = Undo 1 件・dirty・保存しない・
    Live プレビューに映る)。
  - `zen effect preview-status <asset>`: セッション番号・Live・未保存か・指標。
  - `zen viewport screenshot --preview <sessionId>`: プレビュー窓の PNG(キャプチャ要求の `source = 1`)。
  実機確認(2026-09-24): FX_Debris を開く → 指標がエディタへ届く(約 4 回/秒)→ `effect.edit` で色を変える → Live で 1 回登録・
  プレビューが流し直されて色が変わる・ファイルは元のまま・ドキュメントは未保存。タブを閉じる / Live を切ったときの
  保存済みへの復帰は、閉じる操作の口が無いので実機では未確認(制御フローとコードで確認)。

---

## 7. ランタイム結線(E1 前半 実装済み・2026-09-23)

| 層 | 実体 | 役割 |
|---|---|---|
| cook | `EffectCooker`(ZenEditor.Effect/Cook)→ `EffectProduct`(ZPRB)+ Part ごとの Update / Init / Evaluate の DXIL(bulk chunk・CAS) | `RuntimeUsesCookedOutput`。CacheStamp = コード + ZnShaders と Effects/Modules の .slang 内容 + コンパイラ |
| Engine | `ResEffect`(純 CPU。blob の view + DXIL を保持)/ `EffectComponent`(資産・seed・playing) | コンポーネントは再生 API を持たない(AnimationComponent と同じ分離) |
| RenderIntegration | `EffectRenderBinder`(Binders/EffectBinders.cpp) | ResEffect → `EffectDesc`(Renderer は Res* を知らない)。資産の差し替え = Rebuild(最初から再生)。transform 変化 = UpdateState |
| Renderer | `EffectFeature`(IRenderFeature)+ `EffectNode`(BeforeTransparents 15) | GPU 実体・シミュレーション・Translucent リストへの DrawIndirect |
| シェーダ | `Passes/EffectSimulation.slang`(Reset / Spawn / Finalize。エンジンのシェーダビルド)/ `Passes/EffectSprite.slang` | 固定カーネルは全 Effect 共通。Pass 定数(b2)は生成ミラー `gEffectCB` |

- **フレーム内の位置**: `EffectNode` は `SceneDepthProduct` の最終版(ライティング後)を読むので BeforeTransparents
  (Water の後・Translucent の前)。device のフレーム番号で 1 フレーム 1 回(view が増えても 1 回)。dt は view 時刻の差を 0..0.1 秒に丸める。
- **半透明パスとの受け渡し(TranslucencyPass.md §6 の `ResourceUse[]` の代わり)**: シミュレーションの最後に
  「描画で読む状態(args = IndirectArgs / 表示 SoA = SrvNonPixel)へ遷移させるだけのパス」を置き、import の final 状態も同じにする。
  以後これらを触るパスはグラフに無いので、半透明パスは宣言なしで正しい状態のバッファを読める。汎用の `ResourceUse` は、
  同じことを必要とする 2 例目が出たときに作る。
- **色は表示基準(v0)**: スプライトの色は露出で割り戻して HDR に書く(`ResolveExposure`。自動露出の常駐状態 = 1 フレーム前の値)。
  HDR にそのまま書くと exposure × トーンマップで飽和して白くなる(Grid.slang と同じ理由)。粒のライティング(§8-1)が入ったら、
  その経路はシーンの放射輝度で書く。
- **実機確認**: `effect.spawn <cooked の絶対パス> [距離] [周回半径] [周回 deg/s]` / `effect.clear`(Entry/Private/EffectConsole.cpp)。
  資産は `zen effect preset <folder> <name> sparks|smoke|debris` → `zen cook` で作る。
  2026-09-23 に Sponza で 3 種類を目視: 火花(速度方向に伸びたオレンジの筋)/ 移動する煙(周回する発生源の軌跡に帯状に残る)/
  破片(深度衝突で床に止まる)。
- **ソフトフェード(実装済み)**: 半透明パスが b2 のパス定数 `TranslucentPassConstants`(シーン深度の SRV・解像度。
  `ZnShaders/Scene/TranslucentPassConstants.slang`)を全 packet の前に 1 回設定し、同じ深度を DSV(読み取り専用)と SRV の両方で
  読む(RenderGraph が DsvRead + SrvPixel を合成する。TranslucencyPass.md T1)。スプライトは背後の面との奥行き差が
  `Renderer.SoftFade`(m。既定 0.25、0 = しない)以下で薄くなる。A/B 用 CVar `r.Effect.SoftFade`。
- **C#(実装済み・interop v25)**: `ZenManaged.Effect` = `Spawn(ResourceId<ResEffect>, 位置[, 回転, seed])` →
  Entity(Transform + EffectComponent)/ `SetInput(entity, "名前", float | Vector2〜4 | int | uint | bool)` / `Stop(entity, CompleteAndFade | Kill)` /
  `Play`。Input の上書きは `EffectComponent` の実行時だけの値(保存しない)で、binder が資産の Input の型と配置を引いて
  GPU の Input 領域へ書く(変わったときだけ。GPU 実体を作り直したら全部入れ直す)。名前は C# 側で FNV-1a 32 にしてキャッシュし、
  境界は数値だけ。資産に無い名前は無視する。検証: ScriptingTests `ScriptEffectTest`(Spawn / SetInput / Stop を実 CoreCLR 経由)、
  値は「種類(float / int / uint / bool)+ ビット列」で境界を越え、`EffectComponent` もそのまま持つ。資産の Input の型への変換は
  binder の 1 か所(同じ種類同士はビットのまま = int の 16,777,217 も丸まらない。型が違うときだけ変換し、整数へは飽和)。
  資産側(Input の既定値・int / uint パラメータの定数と乱数範囲)は float で保存するので ±16,777,216 の整数だけを受け付け、
  それ以外は `ZFX0004` で止める(黙って丸めない)。
  実機ではコンソール `effect.input <名前> <値…>`(同じ経路)で煙の `Strength` による濃さの変化を目視。
  後続: Inputs の型付き struct の生成(文字列で引くのはエディタとデバッグだけにする)、`EffectChannel.Write`(Effect をまたぐ Channel と一緒に E3)。

---

## 8. 未決定・別設計が必要なもの

1. **粒のライティング**: フロクセルの格子は共有できるが、値は共有できない。`FogScattering.rgb` には σs と、視線方向に
   依存する位相関数がすでに掛かっている(VolumetricFog.md §1)。そのまま使うとフォグの密度が粒の明るさに混ざる。
   粒用の「入射光」を何で保存し、何を参照するか(froxel ごとの SH / アンビエント+主光源 等)を別途契約にする。
   Lit パーティクル、粒ごとの lighting atlas(Killzone SF / CoD の前例)、フロクセルへの密度書き込み(Volume 描画)は、
   その契約ができてから。
2. 子が親の粒に追従する機能(§4 末尾)。
3. 容量の運用(cook 時固定で開始。実行時の上限 CVar は需要次第)。
4. 粒ごとのソート(GPU radix sort)、compute による粒の描画(タイル分割)、低解像度描画。いずれもオーバードローと
   ソートの問題を実測してから判断する。半透明への VRS は前例で失敗しているので採らない。

---

## 9. フェーズ

**最初の到達点**: 次の 3 種類を、同じ仕組みで作って編集できること。
出生情報、継続更新、イベントの 3 つの設計を、この 3 つで確かめる。
- **火花**(Burst + 初速 + 重力 + 年齢で色/サイズ)
- **移動する物体の煙**(PerDistance spawn + 出生位置の保持 + Current Input の強さ)
- **衝突して子を出す破片**(Update での深度衝突 + 衝突時 `emit` → FromChannel で子の火花)

- **E0 — 契約とコンパイル(2026-09-23 実装済み)**: `EffectModule.slang`(取り決め)・`EffectSimulation.slang`(骨格)、
  標準モジュール 16 個、`ZenEditor.Effect`(資産 `Zen.Effect`・見出しパーサ・属性の分類とレイアウト・View 型と融合カーネルの
  生成・実コンパイル・`ZFX0001` 検査・診断の書き戻し)、プリセット(火花 / 移動する物体の煙 / 破片)、`zen effect compile`
  (`--json` / `--source-dir` / `--no-shader`)。テスト `ZenEditor.Tests/EffectCompilerTests.cs`(16 件)。
  **E0 から外したもの**: `effect.simulate`(GPU のランタイムが要るので E1)、ZPRB product(E1)、エディタ App への登録(E2)。
- **E1 — ランタイム**: **前半 実装済み(2026-09-23。§7)**: EffectCooker と ResEffect、GPU シミュレーション(状態を更新方式)、
  Evaluate(compute)、Sprite、半透明パスへの接続、`effect.spawn` での 3 種類の目視。
  **Effect 内の Channel も実装済み(§4)**。
  **`effect.simulate`(§6)・ソフトフェード・C# の Spawn / SetInput(§7)も実装済み = E1 完了(2026-09-23)**。
- **E2 — エディタ(2026-09-23 実装済み。§6)**: `effect.dump` / `apply`(TOML)、`ZFX0002`(本文の字句検査)、
  `EffectDocument`(Undo)、スタック UI + 詳細 + テキスト + 診断、埋め込みプレビュー(床 / Loop / Move / Live)と指標。
  テスト: `EffectTomlTests`(5)・`EffectDocumentTests`(6)・`EffectCompilerTests` に ZFX0002 と CookToFile、
  UITests `EffectEditorViewTests`(6)。ランタイム側はスタンドアロン(`preview.effectfile`)で 3 種類を目視し、指標が
  破片 → Channel → 子の火花、煙の移動距離 spawn(約 47/秒 + Rate 5/秒)まで期待どおりなのを確認。
  **残り**: GPU 時間、bounds 計測ボタン、グラデーション / カーブの専用エディタ、`.slang` の自動再読み込み、
  反映時間の計測、`effect.capture`、DXIL probe 検査。
- **R1 — Effect の参照(§1-1。2026-09-24 実装済み)**: 参照の欄・Input の結び付けとコピー表・参照ごとの配置 / seedSalt /
  inputBase・Channel の分離・Bounds の合成・1 段制限(`ZFX0010`)・依存と再 cook・エディタの参照行(配置・Input・切り離し)。
  **残り**: Channel の分離の GPU 実機確認、エディタの参照行 / 詳細の UITests、子を別タブで編集中の未保存の内容を親の Live に映す口。
- **E3 — 広げる**: Effect をまたぐ Channel(ゲーム側からのまとめ spawn)、実行方式の自動選択(§3-3 A)、
  計測で必要と分かった場合の個別 dispatch 経路(§3-3 B)、Ribbon / Mesh、フリップブックのモーションベクトル補間。
- **E4 — 表現力**: 粒のライティング契約(§8-1)と Lit / Volume 描画、親への追従、GPU ソート、VAT、LOD と予算。

---

## 付録 A. 調査の出典(2026-09-23)

凡例: [確認] = 一次資料の本文で確認 / [要約] = アブストラクトや二次記事のみ

**著述モデル・アーキテクチャ**
- [確認] Marshall Robin, "Effects Techniques Used in Uncharted 3", GDC 2012 — 生成用と更新用に分かれた式 → 分岐なしのベクトル VM。
  常駐コンパイラでホットリロード。旧マクロ言語は見えにくいのが反省点。https://www.gamedevs.org/uploads/effects-techniques-uncharted-3.pdf
- [確認] Artem Kovalovs, "GPU Driven Effects of The Last of Us: Part Two", SIGGRAPH 2020 Talks — 粒バッファ上の compute ジョブ列。
  システム間で共有する spawn-hint バッファ。https://history.siggraph.org/wp-content/uploads/2022/08/2020-Talks-Kovalovs_GPU-Driven-Effects-of-The-Last-of-Us-Part-Two.pdf
- [要約] Brandon Whitley, "The Destiny Particle Architecture", SIGGRAPH 2017 Advances — 式 → HLSL / CPU・GPU 両用のバイトコード。
  1 秒未満の反映。https://advances.realtimerendering.com/s2017/index.html
- [要約] Bill Rockenbeck, "The inFAMOUS: Second Son Particle System Architecture", GDC 2014 — テキストの式言語 → PSSL の非同期 compute。
  https://www.gdcvault.com/play/1020367/
- [要約] Housemarque(Alienation / Returnal)— パーティクル型 = HLSL を含むテキストファイル。粒とエミッタを区別しない。
  https://80.lv/articles/returnal-developers-discuss-the-particle-system-used-in-the-game-s-vfx
- [確認] Niklas Frykholm, "Scripting Particles", GDC 2014 — 命令を n 要素へ一括適用する WideVM。
- [確認] Niagara Lightweight Emitters(5.4 Experimental、固定モジュールのみ)
  https://dev.epicgames.com/documentation/en-us/unreal-engine/niagara-lightweight-emitters-overview
- [確認] Niagara Data Channels(Experimental。常駐リスナーシステムでまとめて処理)
  https://dev.epicgames.com/documentation/unreal-engine/niagara-data-channels-overview
- [確認] Unity VFX Graph Custom HLSL — `inout VFXAttributes`、読み書きする属性をソースの正規表現で推定、共有時にレイアウト差でエラー。
  https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.2/manual/Block-CustomHLSL.html
- [確認] PopcornFX v1 → v2 — テキストスクリプトからノードへ移行(再利用、見通し、保存属性を明示しなくてよいこと)。
  https://documentation.popcornfx.com/PopcornFX/v2.25/popcornfx-overview/v1-vs-v2.html
- [確認] Godot 4 particle shader(固定レイアウト+`start`/`process`)、Bevy Hanabi(`Modifier::attributes()` で明示宣言)。

**描画・ライティング**
- [確認] Michal Valient, "Taking Killzone Shadow Fall Image Quality into the Next Generation", GDC 2014 — 粒用 G-Buffer
  (8x8〜1x1 の参照点)、3D Scattering Amount Buffer への粒の書き込み。(リポジトリ直下 `kzsf_gdc2014.pdf`)
- [確認] Activision, "Practical Order Independent Transparency" — 粒 1 つに 8x8 texel の lightmap(0.20ms)、Compute Sprites。
  https://research.activision.com/content/dam/atvi/activision/atvi-touchui/research/tech-reports/docs/PracticalOIT.pdf
- [確認] Hillaire, "Physically-based & Unified Volumetric Rendering in Frostbite", SIGGRAPH 2015 — 粒をボクセル化して消散ボリュームへ
  書き込む(正規化 σt/(voxelCount·voxelVolume)、InterlockedAdd)。時間再投影の残像は未解決と明記。
- [確認] Gareth Thomas, "Compute-Based GPU Particle Systems", GDC 2014 — dead/alive リスト、タイル分割のラスタ化、深度衝突。
  https://media.gdcvault.com/GDC2014/Presentations/Gareth_Thomas_Compute-based_GPU_Particle.pdf
- [確認] Gears Tactics VRS — 半透明パスへの VRS はアーティファクトが深刻で除外。https://devblogs.microsoft.com/directx/gears-tactics-vrs/
- [確認] Klemen Lozar, フリップブックのモーションベクトル補間。https://www.klemenlozar.com/frame-blending-with-motion-vectors/
