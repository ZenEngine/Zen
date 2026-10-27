# ブレンドスペース(AnimBlendSpace)

作成: 2026-09-27。状態: **v1 実装済み(1D・ランタイム・C#・エディタの詳細パネル)。軸の表示とプレビューは未(§10)**。関連: `AnimationModel.md`(実行位相・クロスフェード・ClipMarker・
ルートモーションの契約。本書はその上に乗る)・`CurveAsset.md`(小さなデータ資産の雛形)。

1〜2 個の連続値(軸)で複数のクリップを混ぜる資産。最初の用途は「速度 1 本で 待機 → 歩き → 走り を滑らかに
つなぐ」(`ThirdPersonCharacterScript` の閾値切り替えの置き換え)。

---

## 1. 方針

- **資産は「軸の座標付きのサンプル(クリップ)の集合」だけを持つ。** ロジック(いつ何を再生するか)は持たない。
  選択は C#(将来は条件の表)が行い、評価はエンジンの純関数(`AnimationModel.md` §2-1・§2-4 と同じ分担)。
- **評価器は純関数。** 入力(サンプル・パラメータ・進行状態)→ ポーズ。World / ResourceManager を参照しない
  (`EvaluateAnimation` と同じく、そのまま Worker へ移せる)。
- **既存の再生の仕組みに乗せる。** 再生はハンドル(`AnimPlaybackHandle`)で、クロスフェードの割り込み規則
  (snapshot → 新しい再生源)・priority・Stop・ClipMarker の配送はクリップ再生と共通。
- **v1 は 1D。** データの形は 2D へ広げられるように置く(軸の数を持つ)が、2D の評価(三角形分割など)は作らない。
- **一覧性はデバッグ表示で補う。** 再生源・各サンプルの重み・パラメータ・位相を実行時に見られるようにする(§7)。

## 2. 資産(`Zen.AnimBlendSpace`)

| 項目 | 型 | 意味 |
|---|---|---|
| `AxisName` | 文字列 | 軸の表示名(例 `Speed`)。エディタの表示とデバッグ表示だけに使う |
| `AxisMin` / `AxisMax` | float | エディタの軸の表示範囲(評価には使わない。評価の範囲はサンプルの両端) |
| `Samples` | 列 | サンプル = { `Position`(軸上の位置)・`Clip`(AnimClip への Hard 参照)・`Rate`(再生速度の倍率。既定 1)} |
| `ParameterSmoothing` | float(秒) | パラメータの追従の時定数(0 = 即時)。急な入力の変化で重みが跳ばないようにする |
| `ScaleRateToMatchSpeed` | bool | 軸を「速度(m/s)」と見なし、混ぜた結果の移動速度がパラメータに合うよう再生速度を掛ける(§4) |
| `RateScaleMin` / `RateScaleMax` | float | 上の倍率の上下限(既定 0.5 / 2.0) |

- サンプルは 1 つ以上。位置は cook が昇順に並べる。**同じ位置のサンプルは cook エラー**(重みが定まらない)。
- クリップは Hard の依存(cook の閉包に入る。ブレンドスペースを読み込むとクリップも読み込まれる)。
- ループの有無は再生要求が持つ(同じ資産を 1 回再生にも使える)。

## 3. product(`AnimBlendSpaceProduct`)

```
AnimBlendSpaceProduct {
  dimensions            u8     // 1(2 は予約。1 以外はロード失敗)
  parameterSmoothing    f32
  flags                 u8     // bit0 = ScaleRateToMatchSpeed
  rateScaleMin/Max      f32
  samples               span<AnimBlendSpaceSample>   // position 昇順・同位置なし
}
AnimBlendSpaceSample { clip Guid; position f32; rate f32 }
```

- 軸の表示名・表示範囲はエディタ専用(product に入れない)。
- ランタイムの `ResAnimBlendSpace` は product の view をそのまま持つ(コピーしない)。クリップは Gather が
  `ResourceManager::TryGet` で解決する(資産どうしを実体参照で結ばない = 片方の再ロードで壊れない)。

## 4. 評価(純関数)

**重み(1D)**: パラメータ `p` をサンプルの両端でクランプし、`p` を挟む 2 点 `i`, `i+1` の間で線形に
`w(i+1) = (p - pos(i)) / (pos(i+1) - pos(i))`、`w(i) = 1 - w(i+1)`。サンプルが 1 つなら重み 1。
両端の外側では端のサンプルに張り付く。

**位相の同期(正規化時間)**: 全サンプルを共通の位相 `φ`(0〜1 が 1 周)で進める。
- 1 周の長さ `D = Σ w(k) * duration(k) / rate(k)`(重みで混ぜた周期)。
- `φ += Δt * rate / D`(`rate` = 再生要求の rate × 速度合わせの倍率)。
- 各サンプルは時刻 `frac(φ) * duration(k)` でサンプル(非ループは `φ` を 1 でクランプ)。
- 歩きと走りのように長さの違うクリップでも、足の運びの位相が揃う(同じ足で着地する)。
  **前提: サンプルのクリップは同じ位相で始まる**(例: 左足の接地から始まる)ように作られていること。
  接地マーカーで合わせる同期(sync marker)は次の段階(§9)。

**速度合わせ(`ScaleRateToMatchSpeed`)**: 各クリップの `averageLinearVelocity`(cook 時に事前計算済み)を重みで
混ぜた速度 `v = Σ w(k) * averageLinearVelocity(k) * rate(k)` と、パラメータ `p` の比 `p / v` を再生速度に掛ける
(`RateScaleMin`〜`Max` でクランプ。`v` がほぼ 0 = 待機だけの区間は 1)。足の滑りを減らす。

**パラメータの追従**: `ParameterSmoothing > 0` なら、評価に使う値を目標値へ指数的に近づける
(`s += (target - s) * (1 - exp(-Δt / T))`)。最初の評価は目標値から始める。

**合成**: 重みが 0 でないサンプルだけをサンプルし、`BlendPoses` で混ぜる(1D は最大 2 つ)。
クロスフェード中は、既存の規則どおり snapshot → このブレンド結果を混ぜる。

**ClipMarker**: **重みが最大のサンプル**(同重みは位置の小さい方)のクリップのマーカーだけを発火する。
掃引区間はそのクリップの時刻(前の `φ` と今の `φ` をそのクリップの長さへ写したもの)。足音などが 2 重に鳴らない。
記録する weight はそのサンプルの重み × クロスフェードの重み。

**ルートモーション**: 既存と同じく記録済み・未消費(`AnimationModel.md` §2-7)。

## 5. 再生の API

**C++**(`WorldAnimationAttachment`): `AnimPlayRequest` に再生源として `blendSpace`(`TResourcePtr<ResAnimBlendSpace>`)と
`blendParameter`(初期値)を足す。`clip` と `blendSpace` はどちらか一方。ハンドル・priority・Stop・フェードは共通。
`SetBlendParameter(handle, value)` を足す(stale は no-op)。

**C#**(2026-10-28 に部品とハンドルのメソッドへ。GameplayScriptingModel.md §7):
```csharp
AnimPlaybackHandle SkinnedMeshComponent.PlayBlendSpace(in AnimBlendSpacePlayRequest request);
bool AnimPlaybackHandle.SetBlendParameter(float value); // 終わった再生は false・クリップのハンドルは例外
```
`AnimBlendSpacePlayRequest` = { `BlendSpace`, `Parameter`, `Loop`(既定 true), `Rate`, `Fade`, `Priority` }。
スクリプトのフィールドは `[ZnProperty] public ResAnimBlendSpace Locomotion;`(hard 参照のマーカー型。付いた時点で
エンジンがロードしてピンする。`ResCurveFloat` と同じ流儀)。

`GetStatus` の `time` は、ブレンドスペースでは位相 `φ`(1 周 = 1.0。ループでは単調に増える)。

interop は v30。

## 6. エディタ

- 資産の型は `ZenEditor.Mesh`(アニメーション資産のドメイン。AnimClip / Skeleton と同じ場所)。cook は C# の
  `AnimBlendSpaceCooker`(生成 writer で product を書く。クリップを Hard の依存にする)。
- 編集画面(v1): 詳細パネルで軸とサンプルの列を編集する(Material Parameter Collection と同じ構成)。
  サンプルのクリップはアセットピッカー(AnimClip に絞る)。
  実体は App の `DetailsAssetEditor`(データ資産の共通の詳細パネル編集タブ。Material Parameter Collection も同じものを使う)。
- 次段: 軸の上にサンプルを点で並べる表示、プレビュー(パラメータのスライダーでキャラクターが混ざる。
  既存のアニメプレビューの仕組みに載せる)。

## 7. デバッグ表示

- コンソール `anim.dump`: 評価中の全エンティティについて、再生源(クリップ / ブレンドスペース)・
  パラメータ(目標値と追従後の値)・両隣のサンプルの位置と重み・位相・速度合わせの倍率・1 周の長さ・フェードの状態を
  1 回ログへ出す(毎フレーム流すとログが埋まるので、呼んだときだけ)。
- 次段: エディタのパネルで時間軸をさかのぼって見る表示。

## 8. テスト

- EngineTests(純関数): 重み(内側・両端・範囲外・サンプル 1 つ)、位相の同期(長さの違うクリップが同じ位相)、
  非ループの末端、速度合わせ(倍率とクランプ・待機区間)、追従、ClipMarker の支配サンプルだけの発火、
  クリップ再生 ⇔ ブレンドのクロスフェード(ポップしない)、product の検証(位置の順・次元・範囲外参照)。
- ScriptingTests: C# からの再生・パラメータ更新・状態の往復。
- ZenEditor.Tests: cook(並べ替え・同位置のエラー・Hard の依存)。

## 9. やらないこと(今は)

- 2D の評価(方向 × 速度。三角形分割)。
- 接地マーカーでの同期(sync marker)。
- 加算ブレンド・レイヤー・ボーンマスク。
- ステートマシン / 条件の表(Chooser 相当)の資産。
- ルートモーションの消費(ストライドワーピング等は別の設計)。

## 10. 実装(2026-09-27)

- C++: `ZnEngine/Assets/Products/AnimBlendSpaceProduct.h`・`ResAnimBlendSpace`(`Zen.AnimBlendSpace`)・
  `AnimPlayback.h` の `ComputeBlendWeights1D` / `PlaybackState::PlayBlend` / `SetBlendParameter`(評価は
  `EvaluateAnimation` の中。純関数のまま)・`WorldAnimationAttachment` の再生源(資産と全サンプルのクリップが揃ってから始める)・
  `SetBlendParameter`・`DumpDebug`(`anim.dump`)。
- C#: `ResAnimBlendSpace`(hard 参照のマーカー)・`SkinnedMeshComponent.PlayBlendSpace` / `AnimPlaybackHandle.SetBlendParameter`・
  `AnimBlendSpacePlayRequest`。interop v35。
- エディタ: `ZenEditor.Mesh/AnimBlendSpaceAsset.cs`(資産・factory・`AnimBlendSpaceCooker`)・App の `DetailsAssetEditor`。
- サンプル: `ThirdPersonCharacterScript.LocomotionBlendSpace`(割り当てると閾値の切り替えの代わりに使う)。
- テスト: EngineTests `AnimBlendSpaceTest`(重み・位相の同期・非ループ・速度合わせ・追従・マーカー・クロスフェード・
  C# の cook 結果の golden・次元の拒否・添付での再生とパラメータの追従)、ScriptingTests
  `ScriptAnimationTest.BlendSpaceBoundaryRoundTrip`、ZenEditor.Tests `AnimBlendSpaceAssetTests`(golden・並べ替え・検査・補正・依存)。
- 未: 実素材(Idle / Walk / Run のクリップ)でのエディタ上の目視確認、軸の表示、プレビュー。
