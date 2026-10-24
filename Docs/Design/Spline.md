# Spline(SplineComponent)

空間上の曲線を持つコンポーネントと、そのビューポート編集。道・レール・ケーブル・カメラの軌道・巡回路などの**形だけ**を持ち、
何を沿わせるかは使う側(スクリプト/他のコンポーネント)が決める。

実装: `ZnEngine/Spline/SplinePoint.h` `ZnEngine/Spline/SplineCurve.h` `ZnEngine/Components/SplineComponent.h`
(評価・保存)/ `Engine/Private/Debug/EngineComponentVisualizers.cpp` の `SplineVisualizer`(曲線の表示)/
`EditorRuntime/Private/Visualizers/SplineEditVisualizer.cpp`(ハンドル編集 = コンポーネント編集 visualizer の 1 型。
枠組みは [ComponentEditVisualizer.md](ComponentEditVisualizer.md))。

## 1. 位置づけ

- 追加メニュー: `Misc/Spline`。`RequireComponent = TransformComponent`。同じ Entity に複数付けてよい(個体 = コンポーネント id)。
- 既定は +X へ 4m の 2 点(Auto)。追加直後に見えて掴める形にするため。エディタの新規作成値も同じ
  (SchemaDump が配列フィールドの既定値を出す。§6)。
- 地形の道・川は `TerrainSplineComponent`(同じ Entity の SplineComponent を形として使う。ProceduralLandscape.md §13)。
  アセット側の `TerrainSpline`(折れ線)はその生成物で、エディタが書き戻す。

## 2. 保存するもの

`SplineComponent` の ZNPROPERTY は 2 つだけ:

| フィールド | 型 | 意味 |
|---|---|---|
| `_points` | `TArray<SplinePoint>` | 制御点(**所有エンティティのローカル空間**) |
| `_closedLoop` | `bool` | 最後の点 → 最初の点の区間を足す |

`SplinePoint` = `position` / `arriveTangent` / `leaveTangent` / `type`(`SplinePointType`)。
接線は Hermite の接線(区間パラメータ 0..1 あたりの変化量)。ベジエの制御点に直すと「位置 ± 接線 / 3」。

| `SplinePointType` | 接線の出どころ | 区間 i → i+1 の形(始点 i の種類で決まる) |
|---|---|---|
| Auto | 前後の点から自動(Catmull-Rom)。保存値は読まない | 3 次 Hermite |
| Curve | 手動。入 = 出(出の接線が正本) | 3 次 Hermite |
| CurveBreak | 手動。入と出を別々に | 3 次 Hermite |
| Linear | (手前の曲線区間のために Auto と同じ値を持つ) | 直線 |
| Constant | 同上 | 点 i に留まり、次の点で飛ぶ(長さ 0) |

## 3. 評価(SplineCurve)

- 入力キー = 点の番号 + 区間内の t。開いた曲線は [0, N-1]、閉じた曲線は [0, N]。範囲外はクランプ。
- Auto の接線: 内側 `(P[i+1] - P[i-1]) / 2`、開いた端は隣への差(2 点の Auto = 等速の直線)。閉じた曲線は巻き戻る。
- 弧長: 区間ごとに 16 分割した累積表(各小区間は 3 点 Gauss-Legendre)。距離 → キーは二分探索 + 線形補間 + Newton 3 回。
  可視化の折れ線と画面上の当たりも同じ 16 分割。
- 最寄りキー: 全サンプルの粗探索 → 前後 1 小区間の三分探索(区間の端なら隣の区間も見る)。

### 評価用の曲線のキャッシュ

`SplineComponent::Curve()` が組み立てて持つ(保存しない)。reflection 経由の書き込み(エディタ同期・C#)は setter を通らず
`MarkChanged` だけを通るので、古さは次で判定する:

1. 変更マークの tick が組み立て時と違う → 組み直す。
2. tick が同じでも、組み立て(または確認)したのがその tick のフレーム内なら、同じフレームで後から書かれたかもしれない
   (`MarkChanged` は同一 tick の再マークで tick を動かさない)→ 点列の中身のハッシュで確かめる。
3. 組み立てたのが最後のマークより後のフレームなら、以後の書き込みは必ず tick を動かす → そのまま使う。

setter は即座に捨てる。World 未所属(単体構築)は常に 2 の扱い。

## 4. 実行時 API(C++)

- 点: `NumPoints` `Points` `Point` `SetPoints` `SetPoint` `AddPoint` `InsertPoint` `RemovePoint` `ClearPoints`
  `SetPointPosition(index, pos, space)` `SetPointTangents(index, arrive, leave, space)` `SetPointType` `SetClosedLoop`
  - `SetPointTangents` は Auto / Linear / Constant を Curve にする(Curve は入 = 出にそろう)。
  - `SetPointType` は今の確定済み接線を書き写してから種類を変える(Auto → Curve で形が変わらない)。
- 評価: `GetLength` `MaxInputKey` `GetLocationAtKey` `GetTangentAtKey` `GetDirectionAtKey` `GetRotationAtKey`
  `GetKeyAtDistance` `GetDistanceAtKey` `GetDistanceAtPoint` `Get{Location,Direction,Rotation}AtDistance` `FindKeyClosestTo`
  - すべて `SplineSpace`(既定 Local)を取る。World はエンティティのワールド TRS を毎回合成する。長さは常にローカルで測る。
  - 回転は進行方向を +Z、up(既定 +Y)を +Y に寄せる(`Quaternion::FromLookRotation`)。
- C#: 生成ラッパーは `ClosedLoop` のみ(配列は ZenComponentGen が未対応)。点の操作/評価の interop は未実装(§7)。

## 5. ビューポート編集(SplineEditVisualizer)

コンポーネント編集 visualizer(UE の FComponentVisualizer 相当。[ComponentEditVisualizer.md](ComponentEditVisualizer.md))の標準の 1 型。
選択・当たりの判定・ギズモの差し替え・書き戻し(Undo)は枠組みが行い、ここは Spline の解釈だけを持つ。

- **表示**: 選択中エンティティの Spline の点を画面一定サイズの箱(深度テストなし)で、選んだ点の入/出の接線を線 + 先端の箱で描く。
  曲線そのものは Engine の `SplineVisualizer`(`viz.Spline`。選択に関係なく全個体 = `ComponentVisualizer.md` §2)。選択中は弧長で等間隔(目安 2m・4〜48 個)に
  進行方向の「>」と上方向の緑のひげ(`GetRotationAtKey` のローカル +Y = API が返す回転そのもの)も描く(線 1 本では始点側も上下も分からないため)。どちらもショーフラグ「スプライン」(`viewport.show spline`)で消える。
- **当たり**: 点(9px)・選んだ点の接線の先端(9px)・曲線の折れ線(6px。弧長表と同じ 16 分割)。
- **選択**: 点 / 接線の先端をクリック → 選ぶ(エンティティのピックはしない)。曲線の素のクリックは受けない = エンティティの選択へ。
- **追加**: Ctrl+クリックが曲線に当たったら、その区間の後ろへ Auto の点を足して選ぶ。
- **クリックで描く**(2026-09-27): 点を選んでいる間の、当たりの無い場所への Ctrl+クリックは、枠組みが物理クエリ層(表示中の形状 + 地形)へ
  レイを落とした点(`HandleWorldClick`)へ Auto の点を足す。選んだ点の次へ(末尾の点を選んでいれば末尾へ = 地形を Ctrl+クリックしていくと
  道 / 川が延びる。UE の「Add Spline Point Here」)。当たりが無ければ何もしない(編集を終えて通常のピックへ)。
- **削除**: 点を選んでいる間の Delete はエンティティではなく点を消す(2 点未満にはしない。消せなくても Delete はエンティティへ流さない)。
- **ギズモ**(Local 空間 = エンティティの回転):
  - 点 + 移動 = 位置。点 + 回転/スケール = 入/出の接線を回す/伸ばす(CurveBreak 以外は Curve になる)。
  - 接線の先端 + 移動 = 接線を引く(先端 = 位置 ± 接線 / 3)。Auto/Curve/Linear/Constant は Curve(入と出がそろって動く)、CurveBreak は片側だけ。
- **書き戻し**: 枠組みが `ComponentFieldsChangedMsg`(コンポーネントの全量)で送る。Spline 専用の IPC もエディタ側のコードも無い。

## 6. 配列フィールドの既定値(基盤の変更)

SchemaDump は配列(Vector)フィールドの既定値を出していなかった(エディタの新規作成値が常に空配列)。
要素が scalar / enum / struct の配列は要素ごとに出す(空配列は `[]`)。エディタのローダーは struct 既定のサブフィールドを
**schema の型で**読む(enum = `EnumValue`・float = float・配列 = `ArrayValue`)。schema に居ない名前だけ JSON の種別から推定する。
現状、中身のある配列既定を持つのは `SplineComponent._points` だけ。

## 7. 未実装・次の候補

- C# スクリプトからの点の操作と評価(interop 関数 + ラッパー。`GetLocationAtDistance` 等)。
- 点ごとの回転(ロール)・スケール(道幅など)。
- ハンドルの複数選択、Alt+ドラッグでの複製(Alt+LMB がオービットに先取りされるため入口の設計が要る)。
- 沿わせる側: スプラインメッシュ(区間ごとのメッシュ変形)、スプラインに沿った配置(手続き配置との統合)。地形スプラインは `TerrainSplineComponent` で統合済(2026-09-27)。
- エディタの詳細パネルでの点の編集は汎用の配列エディタのまま(点の種類の一括変更などの専用 UI は無い)。
