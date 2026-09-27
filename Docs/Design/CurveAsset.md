# カーブ資産(CurveFloat / CurveVector / CurveLinearColor)

2026-09-23 実装。UE の CurveFloat / CurveVector / CurveLinearColor に当たる「パラメータカーブ資産」。
ゲームプレイ・VFX・カメラなどが、秒 → 値の曲線をアセットとして共有するために使う。

## 1. 形

| 正典型名 | C# ソース | C++ ランタイム | チャンネル | 戻り値 |
|---|---|---|---|---|
| `Zen.CurveFloat` | `CurveFloatAsset` | `ResCurveFloat` | 1(Value) | `float` |
| `Zen.CurveVector` | `CurveVectorAsset` | `ResCurveVector` | 3(X/Y/Z) | `Vector3f` |
| `Zen.CurveLinearColor` | `CurveLinearColorAsset` | `ResCurveLinearColor` | 4(R/G/B/A・線形) | `LinearColor` |

- **チャンネルは独立したスカラカーブ**(X にキーがあって Y に無い、が許される)。`CurveSet` と同じ考え方。
- **時間は int64 tick + 資産ごとの有理レート**(既定 1000/1 = 1ms 刻み)。傾きは「値 / 秒」なので、レートを変えても形は保たれる。
  ランタイム API は float 秒を受け取り、入口で 1 回だけ tick へ換算する。
- キー: tick / value / inSlope / outSlope / 補間(Constant / Linear / Cubic=Hermite)/ タンジェントモード(編集専用)/
  重み(下記)。外挿: Constant / Linear / Cycle / CycleWithOffset / Oscillate(チャンネルごとに pre / post)。

### 1-1. 重み付きタンジェント(2026-09-23 追加)

- キーごとに**側フラグ**(入 = bit0 / 出 = bit1)と**重み = ハンドルの水平長(秒)**を持つ。フラグの立った側だけが効く。
- 評価: Cubic 区間でどちらかの端が重み付きなら、区間を (秒, 値) 平面の 3 次 Bezier とみなす。
  - 制御点は P0=(0,v0)・P1=(a, v0+outSlope·a)・P2=(T−b, v1−inSlope·b)・P3=(T,v1)。
  - a / b は出側 / 入側の重み。重み無しの側は T/3、重み付きの側は区間長 T で頭打ち。
  - a, b ≤ T なら時間方向が単調なので、時刻に対して値が一意に決まる。
  - a = b = T/3 なら 3 次エルミートと同じ曲線になる。重みを入れただけでは形が変わらないのはこのため。
- 時刻 → Bezier パラメータの逆算は Newton 法 + 二分法。固定回数(24)・同じ演算順で C# と C++ に同じものを書く。
  - C#: `CurveMath.EvaluateWeightedSegment`
  - C++: `curves::EvaluateWeightedSegment`
- 両端とも重み無しの区間は従来のエルミートのまま(既存の結果はビット単位で変わらない)。
- 重みの欄を持たないキー型(Sequence のキー)では、C++ 評価器は常に重み無しで扱う(`WeightedKey` concept で判別)。
- 編集:
  - 重みを編集できるのは `ICurveModel.SupportsWeightedTangents` のモデルだけ(カーブ資産は true、Sequence は重みを保存しないので false)。
  - 右クリック「Weighted Tangents」で入/切する。入れたとき、未設定の側は隣の区間長の 1/3 で初期化する。
  - 重み付きの側のハンドルは実寸(水平長 = 重み)で描く。つまんでドラッグすると傾きと重みを同時に変える。
    連動モードでも、重みが変わるのはつまんだ側だけ。
  - キーインスペクタの In W / Out W 欄(秒)でも入力できる。重みを持てるキーを選んでいるときだけ出る。
    - 重み付きでない側はプレースホルダ表示。数値を入れるとその側が重み付きになる。
    - 入れた値は [0, 隣の区間長] に丸める。区間の無い側(先頭キーの入側、末尾キーの出側)は触らない。
- product: `CurveProductKey` に `weightMode` / `tanInWeight` / `tanOutWeight` を追加した。
  - レイアウトが変わったので、旧 cooked はロード失敗 → 再 cook になる(CacheStamp で自動的に古い扱いになる)。
  - ロード時に拒否するもの: 側フラグの値域外、負の重み、非有限の重み。
- 重み付き区間を含めて、golden は両言語で一致させている。

## 2. cook と product

- 3 型は **product `CurveProduct` を共有**する(`Engine/Public/ZnEngine/Assets/Products/CurveProduct.h`、`ZNSTRUCT(Product, CsWriter)`)。
  型の区別は封筒の assetTypeId で行う。`channels[i].keyStart/keyCount` から `keys[]` を索引範囲で引く(span はネストできないため)。
- 書き手は `CurveCooker`(`ZenEditor.Curve/Cook`)。キーを tick 昇順に並べ、同じ tick は後勝ちで正規化する。
  チャンネル数は型に合わせ、レート 0 は既定へ直して警告する。Import は無い。
- 読み手の `ResCurveBase::LoadFromBlob` は blob を `AdoptProduct` で保持し、view で評価する(コピーしない)。
  次の場合はロード失敗(= 再 cook 対象)にする:
  - version の不一致
  - 参照範囲の不正
  - チャンネル数が型と合わない
  - tick が昇順でない
  - 補間・外挿が値域外

## 3. 評価器は 1 本

- C++: `ZnEngine/Curves/CurveEvaluation.h`
  - 純関数・状態なし。キー型テンプレート(`CurveProductKey` / `SequenceProductKey` のどちらでも使える)。
  - 共有資源から呼ぶので前回区間ヒントは持たず、二分探索だけで引く。スレッドセーフ。
- 参照実装: `ZenEditor.Controls/Curves/CurveMath.cs` + `CookedFloatCurve.Evaluate`。
  - **演算順と精度の型まで一致させる**: 時刻と Hermite は double、値と傾きは float。
- 言語境界の検証は golden で行う。
  - C# `ZenEditor.Tests/CurveAssetTests.cs` の `GoldenHex` / `GoldenSamples`
  - C++ `EngineTests/CurveAssetTest.cpp` の `CurveProductGoldenTest`
  - 両者は同じ blob・同じ期待値を持つ。レイアウトを変えたら両方を更新する。

## 4. エディタ

- `ZenEditor.CurveEditor`(タブ):
  - `CurveAssetDocument`(UI 非依存)は資産をチャンネルごとの `FloatCurve` に展開し、`CurveEditorState` のトラックにする。
  - 描画・操作は既存の `CurveEditorView` / `CurveKeyInspector` / `TimeRuler`。
- Undo は 1 ジェスチャまたは 1 操作ごとに、資産全体のスナップショットを前後で取る。差分が無ければ積まない。
- 左列はチャンネルの表示トグルと Pre/Post 外挿コンボ。外挿の変更は Undo に積み、表示トグルは積まない。
- 色カーブには評価色のプレビュー帯を出す(線形 → sRGB、アルファは市松の上)。帯の x は `TimeViewport` をカーブビューと共有する。
- 新規作成時の形(New Asset)はどれも 1 秒の 2 キー・Cubic/Auto で、傾き = 割線を埋めて作る。
  - Float: 0 → 1
  - Vector: 0 → (1,1,1)
  - Color: 黒 → 白(A = 1)

### 4-1. 複数キーの編集操作(2026-09-23 追加。`CurveEditorState` + `CurveEditorToolbar`)

カーブ資産エディタ、Sequence のカーブ枠、埋め込みカーブの編集窓は、同じツールバーと同じ操作を使う。

- **変形ボックス**
  - 2 キー以上を選ぶと、外接矩形と 8 つのつまみ(辺の中点 + 角)が出る。
  - つまみのドラッグで拡縮する。基点は反対側の辺・角で、Alt を押すと中心になる。時間方向の拡縮 = Retime。
  - 未選択キーと重なる倍率、または選択キー同士が潰れる倍率は採らない。直前に通った倍率のまま、キーを消さない。
  - `ScaleSelected` も同じ規則になった(旧仕様は後勝ちで潰していた)。
- **数値 Retime**: 倍率 + 基点(最初のキー / 最後のキー / 再生ヘッド)。傾きは 値倍率 / 時間倍率、重みは時間倍率を掛ける。
- **整列**
  - 値は最小 / 最大 / 平均に揃える。
  - 時刻は最初 / 最後に揃える。同じカーブ内で行き先が埋まっているキーは動かさない。
- **等間隔**: カーブごとに、両端を固定して時刻を等間隔にする。値は時刻に比例して並べる。
- **スナップ**
  - 時間(整数 tick)と値(刻み)を切り替えられる。
  - キーへの吸着: ドラッグ中、他の未選択キーの tick と再生ヘッドへ 8px 以内なら吸着する。
  - 時間スナップはつまんだキーの**絶対 tick** に掛ける。格子から外れたキーも格子へ乗る。
- **接線操作**
  - 主キーへ一致: 主キー = 最後にクリック / 選択したキー。そのモード・傾き・重みを他の選択キーへ写す。
  - Broken の統一: 両側の平均の傾きで連動にする。
  - 重みのリセット: 隣の区間長の 1/3 に戻す。
- どの操作も 1 回の編集にまとめる(Undo 1 件)。
- **形を壊さない編集**(2026-09-25)
  - コピー&ペーストはキーの形をそのまま戻す(補間・接線モード・傾き・**重み**)。重みは貼り付け先が重み付きタンジェントを持てるときだけ。
  - クリップボードはコピー元のレートを持ち、時刻を秒で換算して貼る(1000 tick/秒の資産 → 30 tick/秒のシーケンスでも間隔が同じ)。傾き(値/秒)と重み(秒)はレートに依らない。
  - 1 本のカーブからのコピーは、選択中のキーが 1 本の編集可能なカーブに収まっていればそこへ貼る(X → Y)。それ以外は同じカーブ番号。
  - キー挿入(Insert / ダブルクリック)は形を変えない(`CurveMath.SplitKeySegment`)。
    - 重み無しの 3 次区間 = エルミートの部分区間なので、新キーは値と微分だけで済む。
    - 重み付きは (秒, 値) 平面の Bezier を de Casteljau で分け、両側のハンドル長を重みにする。
    - 隣のキーの Auto / AutoSmooth は、今の傾きのまま User に固定する(キーが増えると再計算で形が変わるため)。既にキーがある時刻は何もしない。範囲外は外挿の値と傾きで置く。
  - 時刻欄はビューの表示に合わせる(秒表示なら秒、それ以外はフレーム)。複数選択でも使え、最も早いキーをその時刻へ動かして間隔を保つ。未選択キーに重なる移動はしない。欄は式を受けるので「+0.1」で相対移動。
- **再生ヘッドは Sequence のカーブ枠だけ**(2026-09-25)。カーブ資産エディタと埋め込みカーブの編集窓は時間軸に属さないので、
  再生ヘッドもスクラブも出さない(`CurveEditorView.IsPlayheadVisible = false`、ルーラは `IsScrubEnabled = false` で目盛り + ズーム/スクロールだけ)。
  - このとき Insert / Ctrl+V はポインタ位置の時刻へ、右クリックは「Insert Key Here」/「Paste Here」。
  - 再生ヘッドへの吸着はしない。Retime の「再生ヘッド」基点は最初のキーになる。

### 4-2. サムネイル(2026-09-26)

- Float / Vector = カーブの形(Vector は X/Y/Z を軸色で重ねる)、LinearColor = 時間に沿ったグラデーション(線形 → sRGB、アルファは市松の上)。
- エディタ内で描く(`CurveThumbnailRenderer` = `ILocalThumbnailRenderer`)。ランタイム不要。評価は `CurveAssetDocument`、色の変換は `CurveColorPreview` と同じ。
- 保存済みファイルを読んで描き、Thumbnail セクションへ後書きする(payload は不変)。保存のたびに描き直し、未保持ならコンテンツブラウザの自動要求で描く。

## 6. 埋め込みカーブ(コンポーネントのフィールド。2026-09-23 追加)

- C++: `ZnEngine/Curves/RuntimeCurve.h`。`RuntimeFloatCurve` / `RuntimeVectorCurve` / `RuntimeLinearColorCurve`(ZNSTRUCT)。
  - それぞれ `asset`(`TResourcePtr<ResCurve*>`)+ レート(既定 1000/1)+ チャンネル(`RuntimeCurveChannel` = 外挿 + `TArray<RuntimeCurveKey>`)を持つ。
  - チャンネルは名前付きフィールド(`channel` / `x,y,z` / `r,g,b,a`)。配列の配列は反射が扱わないため。
  - キーのフィールド名は評価器の要件と同じなので、`curves::Evaluate` がそのまま読む(写しを作らない)。`tangentMode` はエディタ専用。
- **資産が優先**: `asset` が設定されロード済みなら資産を評価し、無ければ埋め込みキーを評価する。
- **評価の入口**
  - `Evaluate(seconds, resources)` が通常の入口。guid を毎回 ResourceManager で引く。
    - 読み込み経路(レベル / Prefab / ライブ同期)は `TResourcePtr` に guid だけを入れる(未解決)ので、これが要る。
    - 再ロード後の新しい世代も拾う(ライブ反映)。
  - `Evaluate(seconds)` は解決済みポインタだけを使う。
- **並びの扱い**: 読み込み経路は setter を通らないので、キー列の並びは検証されない。
  - 評価器は区間長 ≤ 0 を見たら左キーの値を返す = 壊れたデータでも NaN やゼロ除算にならない。
  - エディタは常に tick 昇順で書く。
- 保存・cook・ライブ同期は既存の経路(ZTFS / cook JSON / ZPFB / AttachComponent の全体再送)がそのまま通る。
  エディタが実行中の世界へ資産のパスを登録する処理(SceneSyncService)は、struct の中・struct の配列の中の参照も辿るようにした。
- **エディタ**
  - 詳細パネルの 1 行 = 資産ピッカー(子の `asset` を組み込みの規則で)+ 形のプレビュー + 「Edit…」。資産が設定されている間は Edit を無効にする。
  - Edit… でモードレスの編集窓を開く(カーブビュー + キーインスペクタ + ツールバー + チャンネルの表示 / 外挿)。
    - 開いてから閉じるまでが 1 回のライブ編集 = Undo 1 件。変更のたびに書き戻す = ライブ同期。
    - OK / × で確定、キャンセルで開く前の値へ戻す。
  - 登録は `ZenEditor.CurveEditor` が `IPropertyEditorRegistration`(DetailPanel に追加した公開の登録口)で行う。
  - 変換は `RuntimeCurveValue`(StructValue ⇔ FloatCurve の純関数)。

## 7. C# スクリプト(2026-09-23 追加)

- アセット型の値(`ResCurveFloat` / `ResCurveVector` / `ResCurveLinearColor`)を `[ZnProperty]` フィールドにそのまま置くと **hard 参照** になる。
  - C++ の `TResourcePtr<T>` と同じ。
  - `ResourceId<T>` は soft 参照のまま(明示 `LoadAsync`)。
  - 無印のマーカー型は全て hard 参照に使える(`IResourceRef<TSelf>`: guid を持つ値型)。
- **ピン**
  - 値を適用するたびに、managed が hard 参照を集める(生成コード `CollectHardRefs_*`、構造体の中・配列 / List の要素を含む)。
  - それを native のアンカー(`ScriptComponent`)へ渡す(`setScriptHardRefs`)。
  - native は `ResourceManager::Load` の要求ハンドルでピンする = 自動ロード + ピン。
  - アンカーの破棄(detach / Entity 破棄 / PIE の世界破棄)で外れる。
- **評価**: `Curve.Evaluate(seconds)` / `TryEvaluate(seconds, out value)`。
  - native の評価器を呼ぶ(`curveEvaluate`)= C# 側に第 2 の評価器は無い。
  - native は呼ばれるたびに `TryGet` で引き直す = 再ロード後の新しい世代で評価する(ライブ反映)。
  - 再ロード中(新しい世代がまだ Ready でない間)は、直前に評価できた世代で続ける。
  - 未ロードなら読み込みを要求して、今回は評価しない(`Evaluate` は 0、`TryEvaluate` は false)。
- interop は v26。`ResourceKind` に 3 型を追加した(ScriptResourceKindTests が C++ の型 ID と照合する)。

## 8. 未着手

- コンテンツブラウザのサムネイル(カーブ形状や色帯)
- キーの時刻を秒で入力する UI
- Sequence の World への反映(CutsceneModel.md §3 手順 4 以降)。純関数の評価器(手順 3)はこの評価器を使って実装済み
- ColorGradient(ストップ列)と CurveLinearColor の相互変換
- 埋め込みカーブを C# スクリプトから読む口(native コンポーネントの配列フィールドは、今の生成アクセサでは読めない)
