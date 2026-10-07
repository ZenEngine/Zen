# アニメーションのレイヤーと IK(ポーズの後処理)

作成: 2026-10-08。状態: **第 1 段(C++)実装済み**(§5)。C# の interop・デバッグ表示は未。関連: `AnimationModel.md`(実行位相・クロスフェード・ハンドル・priority の契約。
本書はその上に乗る)・`AnimBlendSpace.md`(再生源の 1 つ)・`CollisionChannels.md`(接地レイのフィルタ)。

どのジャンルでも人型キャラクターに要る「ポーズの後処理」の最小セットを足す。

- **レイヤー+ボーンマスク**: 上半身だけ別の動き(エイム・リロード・手を振る)を重ねる。上書き(Override)と加算(Additive)。
- **2 ボーン IK**: 3 関節の鎖(肩・肘・手首 / 股・膝・足首)の端を目標へ届かせる。手の位置合わせ(両手持ち・掴み)の本体。
- **Foot IK**: 足首の真下へ接地レイを撃ち、骨盤を下げて足を地面に置き、足裏を地面の傾きに合わせる。
- **Look-at**: 背骨〜首〜頭の鎖を分担して回し、頭(や胸)の向きを目標へ向ける。

---

## 1. 方針

- **グラフ資産は作らない**(`AnimationModel.md` §2-1・§2-2)。段の**順序はエンジンが固定**し、C# は各段の**入力**
  (再生要求・マスク・目標・重み・有効/無効)だけを Controller の API で渡す。ロジック(いつ何をするか)は C#。
- **評価は純関数**。新しい段もすべて「入力(ポーズ・要求・状態)→ ポーズ」で World / ResourceManager を参照しない。
  World に触る準備(接地レイ・ワールド座標の目標の変換)は Gather 側の位相で済ませる(§2-2)。
- **閉じた集合**: レイヤー数・マスクのエントリ数・鎖の長さ・IK の本数は小さな固定上限。汎用のノードの組み合わせにしない。
- **足りない基盤 API は基盤に足す**: 回転の合成に要る `Quaternion::FromAxisAngle` / `FromTo` を Core に足してテストする。

## 2. 決定

### 2-1. 段の順序(固定)

```
1. ベース再生        既存の PlaybackState(クリップ / ブレンドスペース / クロスフェード)       … local
2. レイヤー           slot 1 → 2 → 3 の順に重ねる(各 slot = 独立の PlaybackState + マスク + 重み)… local
3. model 合成         ComposeModelPose
4. IK の準備(Gather) 接地レイ・ワールド座標の目標 → model 空間
5. IK                 Foot IK → Look-at → 2 ボーン IK(slot 順)                              … model(+ local を同期)
6. Commit             スキニング・ソケット・境界へ
```

- **順序の理由**: Foot IK は骨盤を動かす(上半身ごと下がる)ので最初。Look-at は背骨を回す(腕ごと回る)ので次。
  手の 2 ボーン IK は「最終的な体の向き」に対して手を合わせるので最後(両手持ちの左手は、エイムで回った右手に付いていく)。
- レイヤーは IK より前(エイムの姿勢を作ってから手を合わせる)。

### 2-2. 実行位相(`AnimationModel.md` §2-4 の拡張)

```
C# Update       … Play / PlayLayer / SetTwoBoneIk / SetLookAt / SetFootIk …(コマンド。遅延適用)
  ↓
Gather          … 既存(リソース解決・コマンド適用)+ レイヤーの解決・マスクの重みの構築
  ↓
Evaluate        … 純関数: ベース + レイヤー → pose(local + model)。ClipMarker はハンドル(レイヤー)ごと
  ↓
IK Gather       … メインスレッド: entity のワールド TRS を読み、ワールド目標を model へ。足首の位置(今フレームの
                  レイヤー適用後)から接地レイを撃って結果を入力にする
  ↓
EvaluateIk      … 純関数: (pose, IK 入力, IK 状態)→ pose。平滑化の状態は IK 状態に持つ
  ↓
Commit          … 既存
```

- 接地レイを**今フレームの**足首の位置から撃つために、Evaluate と EvaluateIk の間に IK Gather を挟む
  (前フレームの足首で撃つと、走りで 1 フレーム 8cm ほどずれて段差の縁で足が浮く)。
- 今は全段 PreRender の tick で直列。Worker 化(`AnimationModel.md` §3-7。計測後)では fan-out が 2 回になる
  (Evaluate と EvaluateIk はどちらも純関数なので、境界はもう切れている)。

### 2-3. C# から見た契約(Controller)

| API | 単位 | 意味 |
|---|---|---|
| `PlayLayer(entity, AnimLayerRequest) → AnimPlaybackHandle` | ハンドル | slot 1..3 に再生を置く。ハンドルはベースの `Play` と同じ台帳 = `Stop` / `SetRate` / `SetBlendParameter` / `GetStatus` / `PollEvents` が共通に効く |
| `SetTwoBoneIk(entity, AnimTwoBoneIkRequest)` / `ClearTwoBoneIk(entity, slot, blendOut)` | entity × slot(0..3) | 2 ボーン IK の目標 |
| `SetLookAt(entity, AnimLookAtRequest)` / `ClearLookAt(entity, blendOut)` | entity | Look-at |
| `SetFootIk(entity, AnimFootIkSettings)` / `ClearFootIk(entity, blendOut)` | entity | Foot IK |

- **レイヤーはハンドル、IK は entity 単位の持続状態**: レイヤーは「再生」(終わる・置き換わる・イベントを出す)なので
  ベースと同じハンドルの規則に乗せる。IK は「今この目標に合わせ続けて」という持続する指示で、毎フレーム目標を
  更新するのが普通の使い方(ハンドルの生死を管理させる意味がない)。同じ Set を毎フレーム呼んでよい(値を置くだけ)。
- **重みのフェード**: IK の各要求は `weight`(目標)と `blendTime`(秒)を持ち、実際の重みは評価で線形に追従する
  (急に有効にしても飛ばない)。Clear は目標重み 0 へのフェードで、0 に着いたら状態を捨てる。
- C# の interop(`ZenManaged/Animation.cs` と ScriptHost の関数表)は**第 2 段**(§5)。第 1 段は C++ の
  Controller API と純関数とテスト。

### 2-4. レイヤー

- **slot は 1..3**(`kMaxAnimLayers = 3`。0 はベース)。slot ごとに独立した `PlaybackState`。
- **priority は slot の中だけ**で効く(`AnimationModel.md` §2-11 の最小意味論をそのまま slot ごとに)。比べる相手は
  slot の**今の再生**(ハンドルが生きているもの)だけ。Stop 済みでフェードアウト中の寄与は誰のものでもない(比べない)。
- **重み**: `weight`(0..1)は要求ごとに固定。
- **モード**:
  - `Override`: `out = blend(base, layer, weight × mask[j])`(local。平行移動・スケールは lerp、回転は nlerp)。
  - `Additive`: `layer` の各 joint の**参照ポーズとの差分**を base に足す:
    `t += (t_l − t_ref)·w`、`r = nlerp(I, r_l·r_ref⁻¹, w)·r`、`s *= lerp(1, s_l / s_ref, w)`(`w = weight × mask[j]`)。
    参照ポーズ = **そのクリップのフレーム 0**。再生源はクリップだけ(ブレンドスペースの Additive は無効ハンドル)。
- **slot の遷移 = 「slot を通した後の出力」の snapshot**(ベースの §2-5 と同じ考え方を slot の出力で行う):
  - slot の出力 `S = その slot まで重ねた local ポーズ`。joint ごとの**影響あり** `A[j]`(その slot の再生が
    joint を動かしたか = 実効重み > 0)。
  - **置き換え**(同じ slot への Play)と **Stop(fadeOut)** の瞬間に、直前の評価の `S` と `A` を凍結する(snapshot は
    以後動かない)。前の再生(PlaybackState・マスク・モード・参照)は捨てる。
  - 遷移中(経過 α = 0 → 1、置き換えは新しい要求の `fade` 秒・Stop は `fadeOut` 秒)の slot の出力:
    `out[j] = blend(new[j], snapshot[j], A[j] × (1 − α))`。`new` = 今の base にこの slot の今の再生を重ねたもの
    (Stop なら今の base そのもの)。
  - **新しい再生の立ち上がり**: snapshot が影響していない joint(`A[j] = 0`。空の slot への Play は全 joint)では、
    新しい再生の実効重みを `weight × mask[j] × α` にして 0 から上げる(新しいマスクで初めて動く joint が跳ばない)。
    `A[j] = 1` の joint は全量で重ね、上の式で snapshot から寄せる。
  - **`A` は slot の出力の影響範囲**: 評価ごとに `A[j] = (今の再生の実効重み > 0) または (snapshot が残っていて
    A_snapshot[j] かつ 1 − α > 0)`。Stop 中(再生なし)は snapshot の影響範囲がそのまま残るので、フェード中の
    再 Play・再 Stop でも残っている寄与を落とさない。
  - **スケルトンが変わったら**(joint の並び・数が変わりうる)snapshot・直近の出力・マスクの重み・参照ポーズは
    スケルトンのポインタで識別し、違えば捨てる / 作り直す(snapshot を捨てるのは即時切り替え = 1 回だけ跳ぶ)。
  - これで、マスク・モード・重み・参照ポーズ(Additive)が前後で違っても、置き換え・Stop・フェード中の割り込みの
    どの瞬間も出力は連続する(snapshot は「その時点の出力」なので、何回割り込んでも同じ規則で取り直せる)。
    代わりに、遷移中は前の再生が動かしていた joint だけベースの動きが凍結に混ざる(ベースの snapshot と同じ性質)。
  - fade / fadeOut = 0 は即時(snapshot を取らない)。slot の中の `PlaybackState` は常に fade 0 で Play する
    (slot の中のクロスフェードは上の snapshot が受け持つ)。
- **ハンドルは Stop の時点で stale**(ベースと同じ規則)。
- **マスク**: 最大 8 エントリ `{ jointPathHash, weight }`。joint の重み = **自分か、いちばん近い祖先**のエントリの重み。
  どのエントリの下にも無い joint は 0。**エントリ 0 個 = 全身 1**。
  例: 上半身 = `{ spine_01: 1 }`。背骨で段階的に = `{ spine_01: 0.3, spine_02: 0.6, spine_03: 1 }`。
  スケルトンに無い joint のエントリは無視し、slot ごとに 1 回 warning を出す(黙って全身にしない)。
- レイヤーの ClipMarker はそのレイヤーのハンドルの `PollEvents` で読む(ベースとは混ぜない)。

### 2-5. IK の目標の空間

| 空間 | 意味 | 解決する位相 |
|---|---|---|
| `Model` | メッシュ(スケルトン)の空間。ソケットと同じ | そのまま |
| `World` | ワールド座標 | IK Gather で entity のワールド TRS の逆を掛ける |
| `Joint` | 指定 joint の空間での offset(位置・回転) | EvaluateIk で、**その IK の直前のポーズ**から解決 |

- `Joint` 空間は両手持ち用: 左手の目標 = 「右手 joint から見た銃のグリップの位置」。右手がレイヤーや Look-at で
  動いても付いていく。2 ボーン IK の slot は番号順に解くので、基準の joint を動かす IK は小さい番号に置く。
- World → Model の変換は `ComputeWorldTransform`(model → world = `T + R·(S ⊙ p)`)の逆。量の種類で式が違う:
  - 位置: `p_m = S⁻¹ ⊙ R⁻¹(p_w − T)`
  - 変位・方向(上方向など): `d_m = S⁻¹ ⊙ R⁻¹ d_w`(方向は正規化する)
  - 法線: `n_m = normalize(S ⊙ R⁻¹ n_w)`(逆転置)
  - 回転(目標回転): `q_m = R⁻¹ q_w`(スケールは回転に入れない。非一様スケールでは近似)
  非一様スケールと回転の入れ子は `WorldTransform.h` の合成規則と同じ限界がある。

### 2-6. 2 ボーン IK のソルバ

入力(model 空間): 3 関節 a(根)・b(中)・c(端)。目標位置 t、任意で目標回転、任意で pole(肘・膝を向ける点)、
重み w。関節は `endJoint` の親と祖父(`midJoint` / `rootJoint` を指定すればそれ)。

0. **入力の検証**: 根が中の、中が端の**真の祖先**(親をたどって確かめる。番号の大小だけでは別の枝を弾けない)、骨の長さ l₁ = |b − a|・
   l₂ = |c − b| がどちらも ε より長いこと。満たさなければ **ポーズを変えずに false**(warning は呼び出し側)。
1. **長さ**: `L = clamp(|t − a|, lo, hi)`、`hi = max((l₁ + l₂)(1 − ε), min(|c − a|, l₁ + l₂))`(届かない目標は
   伸び切る手前で止まる。ただしアニメで既に伸び切っていれば今の長さまでは許す)、`lo = min(|l₁ − l₂| + ε, hi)`。
   目標が根と重なる(|t − a| < ε)ときは向きが定まらないので、曲げ(長さ)だけ行い手順 3・4 を飛ばす。
2. **曲げ(中関節の蝶番を保つ)**: b での内角を余弦定理の角へ合わせる。回転軸は今の鎖の面の法線
   `normalize((a − b) × (c − b))` = アニメの膝の曲がる向きを保つ。鎖がまっすぐで法線が出ないときは
   pole、それも無ければ `bendHint`(model 空間の方向)、それも無ければ (c − a) に垂直な固定の軸で曲げる
   (向きが定まらないので、まっすぐな鎖を縮めるなら pole か bendHint を渡すこと)。
3. **向け**: a まわりの最小回転で、端の向きを `t − a` へ。
4. **pole**: pole があれば、a → t の軸まわりにひねって中関節を pole 側へ向ける。
5. **端の回転**: 目標回転があればそれ、無ければ **IK 前の model 回転を保つ**(手首・足首が前腕・脛と一緒に回らない)。
6. **重み**: 根と中の local 回転を IK 前と後で nlerp(w) し、端は **model 回転** を `nlerp(IK 前, 手順 5 の回転, w)` に
   して local を逆算する(local を個別に補間すると、親の回転の補間の積と一致せず端の向きが崩れるため)。

- 骨の長さは変えない(伸縮しない)。

### 2-7. Look-at

- 鎖は最大 4 joint(根 → 先。例: spine_03 → neck → head)、joint ごとの分担 `share`(合計で正規化)。
- `aimAxis` = **最後の joint の local 空間**での「前」の軸。目標へ向けたい軸。
- **向けたい向き D** = IK 前の aim の向き `aim₀` を、「`aim₀` → (aim の原点から目標への向き)」の最小回転の
  角を `min(角, maxAngle)`(既定 70°)× 重み に縮めた回転で回した向き。**角度の予算は常に `aim₀` 基準**なので、
  何段に分けても `aim₀` からの総回転は `maxAngle × 重み` を超えない。
- 根から順に、各 joint が「今の aim → D」の最小回転の `share / 残りの share` を受け持つ(最後の joint は残り全部 = 1)。
  回すたびに子孫の model を合成し直し、D は**今の aim の原点**から測り直す(背骨を回すと頭の位置が動く分の視差だけを
  補正する。予算は上の通り `aim₀` 基準のまま)= 背骨が少し・首が少し・頭が残り、に分かれる。
- ロール(aim 軸まわりのねじれ)は制御しない(最小回転)。目標が真後ろで最小回転の軸が定まらないときは、model の
  上方向を `aim₀` に垂直な面へ射影した軸まわりに回す(上方向が `aim₀` と平行なら `aim₀` に垂直な固定の軸)。

### 2-8. Foot IK

- 設定: 脚(最大 4 本。足首の joint。膝・股は親・祖父か指定)、骨盤の joint、レイの上下の長さ(`traceUp` 0.5m・
  `traceDown` 0.75m)、`maxPelvisDrop`(0.4m)・`maxFootRaise`(0.5m)、`maxFootAngle`(30°)、平滑化の時定数(0.08 秒)、
  接地の基準高さ(model 空間で平らな地面の高さ。既定 0 = model の原点が足元)、レイのフィルタ(`traceChannel`・
  `objectTypeMask`。既定は Pawn 以外)、`weight` / `blendTime`。
- **向きは 3 つ**: レイは**ワールドの鉛直** `upW = (0, 1, 0)`(重力の逆)。足と骨盤を動かす向きは
  `upM = normalize(S⁻¹ ⊙ R⁻¹ upW)`(§2-5 の変位の式)。水平な地面の model での法線は `flatM = normalize(S ⊙ R⁻¹ upW)`
  (法線の式)。一様スケールなら `upM = flatM`、非一様では違う。
- **高さ** = 基準平面(法線 `flatM`、点 `upM × 基準高さ` を通る)から地面の点まで、`upM` の向きに測った距離
  `h = dot(p − upM·基準高さ, flatM) / dot(upM, flatM)`(model の単位)。非一様スケールでも平地なら 0。
  足裏の傾きは `flatM → 地面の法線` の回転(平地なら回らない)。
- 1 フレームの流れ:
  1. (IK Gather)各脚の足首(レイヤー適用後の model 位置)をワールドへ写し、`足首 + upW × traceUp` から `−upW` へ
     `traceUp + traceDown` のレイ(長さはワールドのメートル)。当たれば地面の点(位置の式)と法線(法線の式)を
     model へ写して入力にする。外れは「無し」。
  2. (EvaluateIk)脚ごとの地面の高さ `hᵢ`(上の式)を `[−maxPelvisDrop, maxFootRaise]` に
     収める(外れは 0)。法線は `flatM` から `maxFootAngle` 以内に収める(外れ・下向きは `flatM`)。
  3. `hᵢ` と法線を時定数で平滑化(状態に持つ。初回は平滑化せず目標値から)。外れた次のフレームからは 0 / `flatM` へ
     時定数で戻る(即座には戻らない)。
  4. **重み w(フェード込み)は Foot IK 全体に掛ける**: 骨盤の offset = `w × min(0, minᵢ hᵢ)`(**下げるだけ**。
     いちばん低い足に届くまで腰を落とす)。骨盤 joint を `upM` へ offset だけ動かす(子孫ごと)。
  5. 脚ごとに 2 ボーン IK(重み 1): 目標 = **IK 前の**足首 + `upM × w × hᵢ`、端の回転 =
     `(flatM → 法線の最小回転)^w × IK 前の足首の回転`。pole は無し(アニメの膝の向きを保つ)。
     補正が無い脚(高さ 0・傾き 0・骨盤を下げていない)は解かない。2 ボーン IK の伸び切りの上限は「今の長さ」までは
     許す(目標 = 今の端なら鎖を曲げない)ので、w = 0 や初回の外れでポーズは変わらない。
     w = 0 なら骨盤も脚も IK 前のまま = Clear のフェードアウトで連続に消える。
- **アニメの足の上げ下げはそのまま残る**(地面の高さの差を足すだけ)。振り出し中の足も地面の傾きに沿って上下する。
- 接地レイの口が無い World(物理なし)では Foot IK を掛けない。entity ごとに 1 回 warning(黙って何もしないのではなく
  ログに残す)。`anim.dump` にも出す。

### 2-9. 接地レイの口

- Engine に `IAnimGroundProbe`(純粋仮想。`CastGroundRay(originWorld, directionWorld, maxDistance, filter, outHit)`)。
  Engine は物理を知らない(`WorldAnimationAttachment` は Engine、物理は PhysicsIntegration)。
- `WorldAnimationAttachment::SetGroundProbe(IAnimGroundProbe*)`(非所有)。
- PhysicsIntegration の `WorldPhysicsAttachment` が実装を持ち、`Initialize` で `WorldAnimationAttachment` があれば差し込み、
  `Deinitialize` で外す(`DeclareDependencies` で `Optional<WorldAnimationAttachment>` = アニメが先に初期化・後に終了)。
  中身は `PhysicsWorld::CastRay(…, PhysicsQueryChannelFilter, …)`(シミュレーションのボディ。キャラクターの
  CharacterVirtual はボディを持たないので自分には当たらない)。

### 2-10. 状態の置き場

- entity ごとの `PoseState`(`WorldAnimationAttachment` の中)に、レイヤー 3 slot(`ActionState` 相当+ `PlaybackState`
  +マスクの重みの配列+参照ポーズ+評価出力)と IK の状態(要求・現在の重み・平滑化の値)を足す。コンポーネントには
  置かない(既存と同じ。hot-reload / Undo に強い)。
- 純関数は状態をポインタで受ける(`PlaybackState` と同じ流儀)。

## 3. 型(C++)

```cpp
// ZnEngine/Animation/AnimLayers.h
inline constexpr uint32_t kMaxAnimLayers{ 3 };
inline constexpr uint32_t kMaxAnimBoneMaskEntries{ 8 };
enum class AnimLayerMode : uint8_t { Override, Additive };
struct AnimBoneMaskEntry { uint64_t jointPathHash; float weight; };
struct AnimLayerRequest {            // AnimPlayRequest + slot / モード / 重み / マスク
    uint32_t layer;                  // 1..kMaxAnimLayers
    AnimPlayRequest play;
    AnimLayerMode mode;
    float weight;                    // 0..1
    std::array<AnimBoneMaskEntry, 8> mask; uint32_t maskCount;
};
void BuildBoneMaskWeights(const SkeletonData&, Span<const AnimBoneMaskEntry>, std::vector<float>& out, uint32_t& outUnknown);
void ApplyAnimLayer(const AnimPose& layer, const AnimPose* reference, Span<const float> mask,
                    AnimLayerMode, float weight, AnimPose& inOutBase);   // local のみ

// ZnEngine/Animation/AnimIk.h
enum class AnimIkSpace : uint8_t { Model, World, Joint };
struct AnimIkTarget { AnimIkSpace space; uint64_t jointPathHash; Vector3f position; Quaternion rotation; bool useRotation; };
struct AnimTwoBoneIkRequest { uint32_t slot; uint64_t endJoint, midJoint, rootJoint; AnimIkTarget target;
                              bool usePole; AnimIkTarget pole; Vector3f bendHint; float weight, blendTime; };
struct AnimLookAtRequest    { std::array<uint64_t,4> joints; std::array<float,4> shares; uint32_t jointCount;
                              Vector3f aimAxis; AnimIkTarget target; float maxAngleRadians, weight, blendTime; };
struct AnimFootIkSettings   { std::array<AnimFootIkLeg,4> legs; uint32_t legCount; uint64_t pelvisJoint;
                              float traceUp, traceDown, maxPelvisDrop, maxFootRaise, maxFootAngleRadians,
                                    smoothingSeconds, groundHeight; int32_t traceChannel; uint32_t objectTypeMask;
                              float weight, blendTime; };

// 純関数(model 空間。pose の local と model を両方更新する)
bool SolveTwoBoneIk(const SkeletonData&, AnimPose&, const AnimTwoBoneIkChain&, const AnimTwoBoneIkGoal&);
bool ApplyLookAt(const SkeletonData&, AnimPose&, const AnimLookAtChain&, const Vector3f& targetModel, ...);
void EvaluateIk(const AnimIkEvalInput&, AnimIkState&, AnimPose&);  // 段 5 全体(Foot → LookAt → 2 ボーン)

// ZnEngine/Animation/AnimGroundProbe.h
struct AnimGroundHit { Vector3f position; Vector3f normal; };
struct AnimGroundTraceFilter { int32_t traceChannel; uint32_t objectTypeMask; };
class IAnimGroundProbe { public: virtual bool CastGroundRay(const Vector3f& origin, const Vector3f& direction,
                         float maxDistance, const AnimGroundTraceFilter&, AnimGroundHit&) const = 0; };
```

- 名前で書く joint は `HashJointPath`(スケルトンの joint のパス)。Gather が joint 番号へ解決する(見つからない joint を
  含む要求は掛けず、要求ごとに 1 回 warning)。

## 4. テスト

| テスト | 確かめること |
|---|---|
| CoreTests `QuaternionTest` | `FromAxisAngle`(既知の回転)・`FromTo`(一般・同じ向き・真逆) |
| EngineTests `AnimIkTest`(純関数) | 2 ボーン IK: 届く目標に端が一致・骨の長さ不変・届かない目標で伸び切り手前・pole 側へ中関節・端の model 回転が保たれる/目標回転に一致・**中間の重み(0.5)でも端の model 回転が保たれる**・重み 0 で不変・まっすぐな鎖を bendHint で縮める・退化(骨の長さ 0・並び不正)はポーズ不変で false・目標が根に重なっても壊れない。Look-at: aim 軸が目標を向く・maxAngle で頭打ち(**多関節・部分重みでも aim₀ からの総回転が上限以下**)・分担の比・真後ろ(aim が上方向と平行でも向く)。Foot IK: 段差で骨盤が下がり両足が地面の高さ・法線で足首が傾く(上限付き)・**初回の外れは不変 / 接地 → 外れは補正が時定数で減衰**・平滑化が目標へ近づく・重み 0 で骨盤も脚も不変・中間の重みで骨盤と足が比例 |
| EngineTests `AnimLayersTest`(純関数) | マスクの重み(いちばん近い祖先・空 = 全身・未知の joint の数)・Override がマスク外を変えない・Additive がフレーム 0 との差分だけ足す |
| EngineTests `AnimLayersIkAttachmentTest` | 添付経由: PlayLayer のハンドルで Stop / GetStatus / PollEvents・同じ slot の priority(Stop 済みのフェード中は比べない)・空の slot へのフェードイン・**置き換えと Stop の瞬間に出力が連続(マスク・モードが違っても)**・ベースの Play がレイヤーを壊さない・ブレンドスペースの Additive は無効。World 空間の手の IK(entity を動かして回しても届く)・Joint 空間の目標・Foot IK(テスト用の地面の口。entity を傾けてもレイはワールドの鉛直)・口が無いときは掛けない |
| PhysicsTests `AnimGroundProbeTest` | `WorldPhysicsAttachment` が口を差し込み/外す。実ボディの床に Foot IK が乗る |

- わざと壊すと落ちること: ソルバの pole の符号を逆にする・マスクの祖先の探索を「自分だけ」にする、などで該当テストが落ちるのを確認する。

## 5. 段階

1. **第 1 段 — 済(2026-10-08)**: Core の回転 API(`Quaternion::FromAxisAngle` / `FromTo` / `AngleRadians`)・
   純関数(`AnimLayers.h` / `AnimIk.h`)・`WorldAnimationAttachment` の Controller API と位相(`GatherLayers` /
   `EvaluateLayers` / `GatherIk` → `EvaluateIk`)・物理の接地レイの口(`WorldPhysicsAttachment` の Initialize で差し込む)・
   テスト(§4。わざと壊して落ちることも確認: pole の符号・マスクの祖先の継承・新しいマスクの立ち上がり)・`anim.dump`。
2. **第 2 段**: C# の interop(`Animation.PlayLayer` / `SetTwoBoneIk` / `SetLookAt` / `SetFootIk` …)と
   ScriptingTests の往復。サンプルの `ThirdPersonCharacterScript` に Foot IK と Look-at を入れる。
3. **第 3 段**: デバッグ表示(IK の目標・接地レイ・pole の線を DebugDraw に)。

## 6. 非目標(今回)

- フルボディ IK・FABRIK / CCD(多関節)・ペアアニメーション(2 人の同期)・ラグドールとの混合・Aim Offset の資産
  (= Additive レイヤー+ブレンドスペースの組み合わせで後から)・関節の角度制限・レイヤーの mesh 空間の回転ブレンド。
