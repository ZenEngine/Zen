# インク陣取りシューター — 不足機能の洗い出しと補填計画

作成: 2026-09-27。状態: **調査・計画(未着手)**。
題材: `E:\inkwave-main\inkwave-main`(three.js 製 4v4 陣取りシューター、MIT)。
目的: 同種のゲームを Zen で作るために、エンジンに**足りない汎用機能**を洗い出し、補填の順序を決める。
同時に「**AI がこのゲームを作り切れるには何が要るか**」を設計の要件として扱う。

関連: `GameFramework.md`・`GameplayScriptingModel.md`・`Collision.md`・`CameraModel.md`・`AnimationModel.md`・
`EffectSystem.md`・`UiFramework.md`・`PlayPause.md`・`GameTime.md`・`Operations.md`・`TerrainSurfaceComposite.md`

---

## 0. 方針

- **three.js 版の構造は写さない。** 参考にするのは「何を実現しているか」と調整値(速度・時間・半径)だけ。
  グローバルな `G`・可変 dt・無シードの乱数・DOM の HUD といった構造は持ち込まない。
- **エンジンに入れるのは汎用の仕組みだけ。** 「インク」「イカ」「ターフ」という語はエンジン側に出さない。
  エンジンは *塗れる面*・*面の被覆クエリ*・*移動モード*・*ナビ*・*音* を提供し、ゲーム固有のルールは C# のゲームパッケージに書く。
- **正しさの真実(ゲームプレイ)と見た目(GPU)を分ける。** 被覆は CPU 側の決定的な格子が真実、GPU のアトラスは見た目。
  両者は**同じ形状関数**を評価して一致させる(inkwave の設計のうち、唯一そのまま採る骨格)。
- **最初から固定ステップ・シード付き乱数・入力と状態の分離。** ネットワークは後回しにするが、後から足せない決定だけは今決める(§6)。
- **AI が観察・操作・計測できない機能は完成扱いにしない**(§7)。

## 1. 題材の要素と Zen の現状

調査日 2026-09-27。「実装」は .cpp/.cs を確認したもの。

| 要素(inkwave での実現) | Zen の現状 | 判定 |
|---|---|---|
| 塗り: 面ごとにアトラス領域 → GPU で UV 空間にスプラット描画(RGBA8: team/wet/tone/coverage) | 実行時に面を塗る仕組みは無い。デカールは G-Buffer 箱デカールのみ(数千個は無理)。`xatlas` は Thirdparty にあるが未使用 | **無し(最重要)** |
| 被覆の真実: 0.25 m 格子、足元/壁の被覆・領域統計・勝敗集計 | 無し | **無し** |
| インクの見た目: B-spline 再構成・メニスカス高さ・クリアコート・波紋・泳ぎの航跡 | マテリアルグラフはある。クリアコート無し。実行時にマテリアルのパラメータを C# から変える API 無し | **部分** |
| キャラ移動: 地面プローブ+カプセル、S 字加速、コヨーテ/先行入力、泳ぎ、塗られた壁の登攀 | Jolt `CharacterVirtual`(`PhysicsCharacter`)。C# は `SetMoveVelocity`(水平のみ)/`Jump`/`TryGetGroundState` だけ。縦速度・重力・上方向を変えられない | **部分** |
| レイ/スイープ/オーバーラップ | C++ にはある(`PhysicsQueryScene` は線形走査)。**C# に公開されていない**。接触/重なりイベント無し | **部分** |
| 金網(人は立てる・イカ/弾は通る) | 衝突レイヤーは Static/Moving/Query の固定 3 種。クエリごとのマスクが細かく指定できない | **部分** |
| 武器 7 種・弾道(弾道補正の割線法)・掃引カプセル判定・サブ/スペシャル | 汎用の仕組みとしては不要(C# で書く)。要るのは §3.3 のバッチ掃引クエリ | 基盤次第 |
| 試合進行(intro→playing→finish→judge→results)・チーム・リスポーン・スーパージャンプ | GameSession/GameRules/Possess/PlayerStart はある。Match・チームは後回し(GameFramework §11) | **部分** |
| Bot: モード FSM、1 m 格子ナビ+ジャンプ/落下辺、被覆を見た塗り目標の選択 | ナビ・AI とも無し | **無し** |
| カメラ: バネ付きピボット、15 本レイの柔らかいブーム衝突、エイム=カメラ向き | CameraDirector はある。リグのパッケージ(ZnCamera)は設計のみ。サンプルの三人称カメラは衝突無し | **部分** |
| アニメ: 87 骨をバネと IK で手続き駆動・フォーム切替 | 単一クリップ再生+クロスフェード+BlendPoses+レイヤー/マスク・2 ボーン IK・Look-at・Foot IK(C++ のみ。`AnimationLayersIk.md`)。バネ骨・ルートモーション適用・C# からの IK は無し | **部分** |
| VFX: 約 45 のレシピ、着地した液滴が塗る | GPU パーティクル+深度衝突+Channel はある。**着地を CPU/C# に返す口が無い** | **部分** |
| 音: 手続き合成の SE・シーケンサ BGM・3D 定位・バス・ダッキング | **無し**(エンジンにもサードパーティにも無い) | **無し(最重要)** |
| HUD: 毎フレームのデータフレーム、ミニマップ、マップのジオラマ表示 | UiCore/UiFramework F1 まで。**C# から UI を動かす口(F4)が無い**。ミニマップ用の 2 つ目のビュー合成は未 | **部分** |
| イベントバス(hit/splatted/weapon:impact …)で FX・音・HUD を分離 | C# に汎用のメッセージ経路は無い(ポーリング/await が基本) | **無し** |
| レベル = 箱と斜面のリスト、半分を 180° 回転で複製、AO のオフライン焼き込み | ブロックアウト用のブラシ・対称化・実行時の手続きメッシュ API は無い | **無し** |
| 描画: GTAO・ブルーム・グレード・影・動的解像度・品質段階 | GTAO/ブルーム/ACES/CSM/TAA/海あり。動的解像度は無し | ほぼ有 |
| 決定的な freeze/step・入力注入・オートパイロット・操作感の計測 | Pause/Step・Operations CLI/MCP・スクリーンショットはある。**入力注入・リプレイ・計測シナリオ・ゲーム状態の問い合わせ**は無し | **部分** |
| ネットワーク | どちらにも無い(Zen の `Net` はエディタ連携用 TCP のみ) | 後回し |

## 2. 全体構成

```
ゲームパッケージ(C#, Samples/InkTurf)        ← ゲーム固有: 武器・インクのルール・Bot の判断・試合・HUD の VM
  │
  ├─ Zn 汎用ライブラリ(C#)                   ← ZnCamera(リグ)・GameplayMessages・Utility AI の骨組み
  │
エンジン(C++ + C# 公開面)
  ├─ SurfacePaint   塗れる面・被覆格子・GPU アトラス・シェーディング入力      (§3.1 新規)
  ├─ Physics        C# クエリ・バッチ掃引・BVH・接触イベント・移動モード      (§3.2〜3.3 拡張)
  ├─ Navigation     Recast/Detour・オフメッシュ辺・動的コスト               (§3.5 新規)
  ├─ Audio          ミキサ・3D・バス・イベント資産・手続き合成               (§3.6 新規)
  ├─ Animation      IK・レイヤー/マスク・バネ骨・手続きポーズの口             (§3.7 拡張)
  ├─ UI             F4(C# ViewModel)・2 つ目のビュー合成                   (§3.8 拡張)
  └─ Blockout       箱/斜面ブラシ・点対称・手続きメッシュ・AO 焼き込み        (§3.9 新規)
```

## 3. 補填する機能

### 3.1 SurfacePaint(塗れる面)— 新規・最重要

**inkwave との違い**: inkwave は「箱の面 = 長方形」だから面ごとの矩形アトラスで済む。Zen では任意のスタティックメッシュを塗れるようにする。

- **cook 時**: `Paintable` 指定のメッシュに xatlas で**塗り用 UV(専用チャンネル)**を生成し、レベル単位で 1 枚のアトラスにパックする。
  - 目標密度 px/m を指定し、入らなければ密度を下げて詰め直す(inkwave: 4096² で 30 px/m、入らなければ ×0.92)。
  - チャート間に 8 texel の余白を取り、ミップで隣に滲まない範囲にサンプル勾配を制限する(シェーダ側の契約)。
- **被覆格子(ゲームプレイの真実)**: 同じく cook 時に、塗れる面を **0.25 m のセル**に分け、セルごとに
  ワールド位置・法線・面積・「集計に入るか(上向き面 n.y > 0.7)」・「他の形状に埋まっていないか」を焼く。
  実行時は `uint8 owner[]`(0=無し, 1..N=チーム)と空間ハッシュ。
- **スプラット**: `Splat{center, radius, team, seed, kind, stretch}` は**小さな値のイベント**。
  - CPU: 近傍セルに対して形状関数を評価し、owner を更新して「新たに得た m²」を返す(スペシャルゲージに使う)。
  - GPU: 同じイベントを UV 空間に描く。任意メッシュ対応のため「スプラットの球に掛かる三角形を塗り UV 空間で
    ラスタライズし、フラグメントでワールド位置から形状関数を評価する」方式を取る(面ごとの矩形前提を捨てる)。
  - 形状関数(輪郭の揺らぎ・ローラーの帯)は **C++ と Slang の 2 実装 + golden テスト**で一致を保証する(CurveAsset と同じ作法)。
  - 合成: 被覆は MAX(成長を毎フレーム描き直しても冪等)、チームは over(新しい方が勝つ)、乾燥は減算パス。
- **クエリ**: `Sample(worldPos, normal) → owner`・`RegionStats(center, radius, team)`・`Coverage() → チームごとの割合`・`Version`。
  物理のヒットから直接引けるよう、レイの結果に「どの塗れる面のどのセルか」を返せるようにする(§3.2)。
- **シェーディング入力**: マテリアルグラフに「塗りレイヤー」ノード(アトラスと塗り UV を読む)を足す。
  インクの見た目は**ゲーム側のマテリアル関数**に置く(エンジンは被覆・チーム・湿り・トーンのチャネルを渡すだけ)。
  前提として **クリアコート**(または同等の二層)と、**チーム色など実行時に変えるマテリアルパラメータの C# API** が要る。
- **波紋・航跡**: 固定長の表(波紋 24・泳者 4)を uniform で渡す汎用の「面の揺らぎ入力」として持つ。
- **ネットワークに効く点**: 塗りの状態はテクスチャでなくイベント列で再現できる。途中参加は owner 配列の圧縮スナップショットで足りる。
- **既存との関係**: `TerrainSurfaceComposite.md` の「被覆」とは別物にする(地形は地形の仕組みで塗る。塗り UV を持つのはメッシュだけ)。
  地形を塗る必要が出たら、地形の合成パスに同じ被覆格子を入力として足す。

### 3.2 物理クエリの C# 公開と拡張

- `Physics.Raycast / SphereCast / CapsuleCast / Overlap`(層マスク・無視する Body 指定・全ヒット/最近ヒット)を C# に公開する。
- `PhysicsQueryScene` の線形走査を BVH(Jolt の broadphase を使うか自前 AABB 木)に置き換える。ヘッダ自身が要件として書いている。
- 衝突レイヤーを**プロジェクト設定で定義できるビットマスク**にする(金網 = キャラ(人)は衝突・キャラ(イカ)/弾/塗りは素通り)。
- 接触/重なりイベントの受け口(`Collision.md` §6)。スポーン地点の侵入防止・水没判定・拾い物で使う。

### 3.3 弾道のためのバッチ掃引クエリ

弾そのものは C# で持つ(数百発規模)。エンジンは**フレームに 1 回まとめて投げる掃引**を提供する:
`SweepBatch(Span<SegmentQuery>) → Span<Hit>`(線分 vs 世界、線分 vs 「キャラカプセル集合」)。
キャラ判定は物理ボディではなく**見た目の位置(平滑化後)のカプセル**に当てたいので、ゲーム側が渡すカプセル配列を相手にもできる形にする。

### 3.4 キャラクター移動モード

`PhysicsCharacter` は「解くだけ」の層のまま(`Collision.md` の方針どおり)。C# 公開面を広げる:
- 3 軸の速度設定・重力の上書き・**上方向(Up)の変更**(壁登りでは壁法線を上にする)・形状の切り替え(人 1.45 m ⇄ イカ 0.55 m)。
- 地面の法線・地面の Body/セル(塗り判定用)・「段差を上がった量」の取得。
- 見た目の縦の平滑化(段差でのカクつき吸収)はアニメ/描画側の責務にする。

泳ぎ・登攀・ドッジロール・スーパージャンプは **C# の移動モード**として書く。エンジンに「泳ぎ」は入れない。

### 3.5 ナビゲーション — 新規

- Recast/Detour(zlib ライセンス)を導入。cook 時にナビメッシュを焼く。
- **オフメッシュ辺**(ジャンプ 0.5〜1.25 m・飛び降り −3.4 m まで)を自動生成する。inkwave の 1 m 格子を手で作らずに済ませる。
- **動的なエリアコスト**: 塗り被覆を見て「敵インク上は高コスト」をゲーム側がコールバックで与えられるようにする。
- 判断(塗る/戦う/補給/退避)は C# の**ユーティリティ AI の骨組み**+ゲーム側の評価関数。行動木は作らない(v0 の FSM で足りる規模)。
- 知覚は §3.2 のクエリ+塗りの `RegionStats` で組む。エンジン側に「知覚システム」は作らない。

### 3.6 オーディオ — 新規・最重要

- **ミキサ**: デバイス出力(WASAPI/XAudio2 のいずれか 1 本)+自前のミックスグラフ(バス・コンプ・リミッタ・センド/リバーブ)。
- **3D**: リスナーは CameraDirector のビューに付ける。距離減衰・ローパス・パン(HRTF は後回し)。
- **ボイス管理**: 名前ごとの同時発音上限・ボイス盗み・ピッチのランダム幅(±6%)・ダッキング。
- **音のイベント資産**: 「どのサンプル/合成レシピを、どのバスで、どの制限で鳴らすか」をデータにする。コードは名前で鳴らすだけ。
- **手続き合成**: エンベロープ・スイープ・ノイズ・フィルタの小さな DSP グラフを資産として持つ。
  AI は音声ファイルを作れないので、**テキストで書ける合成レシピ**は AI が音を作る唯一の経路になる(§7)。
- **音楽**: 小節境界で切り替えるステップシーケンサ(BPM・スウィング・パターン・強度で重ねる層)。後回しでもよい。

### 3.7 アニメーション

題材はクリップを使わず手続きで動かしているが、Zen では**クリップ中心+手続きの上乗せ**で作る(`Samples/Sandbox/Assets/Chars` の UAL1 系クリップを使う)。
- **足りないもの**: 2 ボーン IK(接地・武器の両手持ち)・レイヤーとボーンマスク(上半身のエイム)・エイムオフセット(ピッチ/ヨー)・
  バネ骨(髪・タンク)・C# から毎フレームの手続きポーズを書き込む口・ルートモーションの適用。
- イカ ⇄ 人の切替は**別メッシュの表示切替+スケールの伸縮**で済ませる(モーフ不要)。

### 3.8 UI・HUD

- UiFramework F4(C# ViewModel)が前提。HUD は「毎フレームのデータフレームを VM に書く」一方向で作る。
- ミニマップ: 真上からの 2 つ目のビューを `UiViewportSlot` に合成する。塗り状況はアトラスでなく**被覆格子を画像化**して重ねる(軽い・見やすい)。
- ジオラマ(マップ表示時の俯瞰)はカメラの遷移+既存の DOF で作れる(題材は CSS のぼかしで代用している)。

### 3.9 ブロックアウトとレベル生成 — 新規

- **箱/斜面ブラシ**(コンポーネント): 形状 → メッシュ・衝突・塗り UV を cook で生成。丸め(ベベル)幅を持つ。
- **点対称ツール**: 半分を作って 180° 回転で複製し、両チームが同じ地形になることを保証する(差分を検出するテスト付き)。
- **実行時の手続きメッシュ API**(C#): ブロックアウトのプレビュー、手続きの小物に使う。
- **AO の焼き込み**: 塗り UV とは別の焼き込み用 UV で。GI プローブ/SSAO で足りれば後回し。
- **テキストで書けるレベル記述**: 「箱と斜面のリスト」をスクリプト/CLI から流し込めるようにする(§7)。

### 3.10 ゲームプレイ用の型付きメッセージ

`hit / splatted / weapon.impact / match.state …` を FX・音・HUD に配るため、C# ライブラリとして**型付きのメッセージチャネル**を置く
(エンジン C++ には入れない)。購読は `LifetimeScope`(GameFramework §8)に紐づけて、Play 終了で必ず外れるようにする。
同期配信・再入禁止・配信順は登録順。題材の「イベントが来なければ状態をポーリングする」逃げ道は作らない。

### 3.11 試合とチーム

GameFramework §11 の Match を実装する: `MatchState`(Intro/Playing/Finish/Judge/Results)・残り時間・
チーム(Participant にチーム番号)・リスポーン待ち・スポーン無敵・結果の集計。判定は SurfacePaint の `Coverage()` を使うだけにする。

### 3.12 小さいもの

- 動的解像度(r.RenderScale を GPU 時間で自動調整)。
- ゲームパッドのグリフ・カーソルの固定/非表示。
- VFX の「着地」を C# に返す口(液滴が塗る)。当面は着地をゲーム側の弾として扱えば不要。

## 4. 補填の順序

| 段階 | 内容 | 完了の判定 |
|---|---|---|
| **P0 基盤** | §3.2 C# クエリ+レイヤー、§3.4 移動 API、固定ステップ+シード付き乱数、§7 の入力注入・状態問い合わせ・計測シナリオ | 箱の部屋でキャラが歩く/跳ぶ/壁に貼り付く動きを CLI から再現・数値で比較できる |
| **P1 塗り** | §3.1 cook(塗り UV・被覆格子)+CPU スプラット+GPU アトラス+塗りレイヤーノード+クリアコート+実行時マテリアル引数 | 撃つと塗れ、`Sample`/`Coverage` が見た目と一致する(golden テスト+スクリーンショット) |
| **P2 遊べる 1 人用** | §3.9 ブロックアウト+点対称、§3.3 掃引、§3.10 メッセージ、§3.11 試合、武器 3 種(シューター・ローラー・チャージャー)、F4 の HUD、カメラのブーム衝突(基本) | 3 分の試合が始まって終わり、勝敗が出る |
| **P3 Bot** | §3.5 ナビ+ユーティリティ AI、残りの武器・サブ・スペシャル | 8 人 Bot 戦が無人で最後まで回る(オートパイロット) |
| **P4 音** | §3.6 ミキサ・3D・イベント資産・手続き合成 | 主要 SE 一式が鳴り、同時発音上限が効く |
| **P5 仕上げ** | §3.7 IK/レイヤー/バネ骨、カメラの仕上げ(柔らかい衝突・揺れ・FOV)、インクのシェーディング仕上げ、ミニマップ、波紋・航跡 | 操作感の計測値が題材の基準値に収まる |
| **P6 ネットワーク** | §6 の方針で | — |

## 5. 詳細設計の分け方

各段階の詳細設計は着手時に個別の設計書へ分ける: `SurfacePaint.md`・`Navigation.md`・`Audio.md`・`Blockout.md`。

## 6. 後から足せない決定(ネットワークを見据えて今決めること)

- シミュレーションは**固定ステップ**(60 Hz)。描画は補間。題材の可変 dt・`airTime += 1/60` のような混在は作らない。
- 乱数は**ストリームを分けたシード付き**(ゲームプレイ用・見た目用)。弾のばらつき・スプラットの seed はゲームプレイ用から引く。
- 操作は**入力(intent)→ シミュレーション**の一方向。プレイヤーと Bot は同じ入力構造体を書く(題材の良い点を維持)。
- 塗りの真実は**イベント(Splat)で再生できる**こと。GPU の状態をゲームプレイの判定に使わない。
- ダメージ・撃破・塗りの確定は 1 か所(将来はサーバー)で行い、FX・音はメッセージを見て後追いで鳴らす。

## 7. AI が同じゲームを作れるために要るもの

題材のリポジトリは「AI(や人)が作業できる形」がよくできている: モジュールの契約書(CONTRACTS/EVENTS/RIG)、
全部がコードで作れる(外部アセットは 2 フォント)、`freeze/step` と計測スクリプト、画面の撮影。
Zen で同じ水準にするには、次がそろっている必要がある。

**(a) 書ける — 全部をテキストで作れる**
- ゲームロジック: C#(ホットリロードあり)。✔
- データ資産(武器表・入力・試合設定): ScriptData を CLI(`zen assets.create`)で作れる。✔ ただし**値の編集操作**が Operations に無い → 追加。
- レベル: §3.9 の「箱と斜面のリスト」を CLI で流し込む口。**無し → 追加**。
- マテリアル/エフェクト: グラフをテキストで生成できるか → エフェクトは `effect.*` あり。マテリアルのグラフ生成操作は**要追加**。
- 音: §3.6 の合成レシピ(テキスト)。**無し → 追加**。
- キャラ・小物: AI はモデリングできない。**既存アセット(UAL1 系)+手続きメッシュ API** の二本立て。ヘッドレスの FBX/glTF 取り込みが失敗する件は**要修正**。

**(b) 見られる — 状態を機械可読で取り出せる**
- `scene.dump`・スクリーンショットはある。✔
- **ゲーム状態の問い合わせ**: C# 側で `[Inspectable]` を付けた状態(試合時間・被覆率・各キャラの HP/インク/モード)を
  Operations の `game.state` で JSON として返す。**無し → 追加**(題材の `window.__inkwave` に当たるもの)。
- ログとメッセージの記録: §3.10 のメッセージを記録して `game.events --since` で読める。

**(c) 動かせる — 再現できる形で操作できる**
- Pause/Step はある。✔
- **入力注入**(アクション単位で `input.inject {action, value, frames}`)と**入力の記録/再生**。**無し → 追加**。
- **オートパイロット**(自キャラに Bot の頭脳を挿す)。P3 の Bot がそのまま使える設計にする。
- ヘッドレス実行(Null RHI)で試合を早回しできる `--play --fixed-step --frames=N --seed=S`。

**(d) 測れる — 良し悪しを数値で判定できる**
- **プレイテストのシナリオ**を C# で書き、CLI で走らせて JSON で結果を返す仕組み
  (題材の `measure-handling`: 加速到達時間・停止距離・旋回・コヨーテ成功率・弾の着弾誤差・カメラの揺れ)。
- 基準値を `Docs/Baselines` に置き、差分で合否を出す。AI の「調整したら良くなったか」の判定はこれに頼る。
- 描画は既存のスクリーンショット+画像比較、性能は `stats.FramePhases`。

**(e) 契約が書いてある**
- 各機能の設計書(本書と §5 の分割先)に、**単位・座標系・値の範囲・イベントの一覧**を必ず書く。
  題材の CONTRACTS.md の「AnimState の各フィールド」の粒度が目安。

この 5 つのうち Zen に**すでにある**のは (a) の C#・ScriptData、(b) の scene.dump/撮影、(c) の Pause/Step。
**足りない最重要**は「ゲーム状態の問い合わせ」「入力注入と記録」「プレイテストのシナリオ実行」の 3 つで、
これはゲームの機能より先(P0)に作る。これが無いと AI は作ったものが動いているかを確かめられない。

## 8. 題材から採らないもの

- 3 つの物理(自前 OBB・自前カプセル・自前地面プローブ)— Jolt に置き換える。
- 87 骨の完全手続きアニメ — クリップ+手続きの上乗せにする。
- 面ごとの矩形アトラス — 任意メッシュの塗り UV にする。
- DOM の HUD・CSS のぼかし — Zen の UI と DOF にする。
- 可変 dt・無シード乱数・グローバル `G`。

## 9. エンジン機能カタログ(P0〜P6)

### 9.0 この表の読み方(AI 向けの約束)

- **ID(`P1-04` など)は固定。** 番号を振り直さない。やめた項目は消さずに状態を「取り消し」にする。追加は末尾の番号で足す。
- 作業・コミット・設計書・テスト名では **ID で参照する**(例: `P0-01 物理クエリの C# 公開`)。
- **状態**は `未` / `設計中` / `実装中` / `実装済` / `実機確認済` / `取り消し` のどれか。変えたら §10 にも日付つきで 1 行書く。
- **依存**に書いた ID が `実装済` になるまで着手しない。
- **完了の判定**は「AI が CLI/テストで確かめられる形」で書く。目視だけの判定は置かない。
- 「UE で言うと」は人間向けの補足。**UE の設計をそのまま写す意味ではない**(Zen の既存方針が優先)。
  UE に相当物が無いものは「無し」と書く。

### 9.1 Zen と UE の用語の対応(補足)

| Zen | UE で言うと | 注意 |
|---|---|---|
| Entity / Component | Actor / ActorComponent | Zen は同じ型のコンポーネントを複数持てる |
| Prefab | Blueprint クラス(の見た目と構成部分) | ロジックは C# スクリプト側 |
| C# `[Component]` スクリプト | Blueprint / C++ の Actor ロジック | ホットリロードあり |
| ScriptData | Primary Data Asset | C# のクラスで形を決めるデータ資産 |
| GameSession | GameInstance の Play 寿命部分 | Play 開始〜停止 |
| ExperienceDefinition | Lyra の Experience | |
| GameRules | GameMode | 開始地点・スポーンの判断 |
| Participant | PlayerState | Body が替わっても残る参加者の状態 |
| Body | Pawn / Character | 操作される Entity |
| Possess | Possess | 入力とカメラの付け替えを 1 操作で |
| CameraDirector | PlayerCameraManager | ビューごとの唯一の書き手 |
| ZnCamera(未実装) | SpringArm + CameraComponent + Camera Modifier | |
| Effect(EffectSystem) | Niagara | |
| MaterialInstance 資産 | Material Instance Constant (MIC) | 実行時に値を変える MID 相当は無い |
| Operations(`zen` CLI / MCP) | Python Editor Scripting + Remote Control API | AI が操作する入口 |
| `play.pause` / `play.step` | PIE の Pause / Frame Skip | |
| cook | Cook | |
| TickScheduler の FixedStep | 物理サブステップ / Async Physics Tick | Zen は固定ステップを契約にする |

### 9.2 P0 基盤(AI が確かめられる状態を先に作る)

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P0-01 | 物理クエリの C# 公開(Ray / Sphere / Capsule / Overlap・全ヒット/最近ヒット・無視 Body) | `Physics` / `ZenManaged/Physics.cs`(新) | `LineTraceSingleByChannel`・`SweepMultiByChannel`・`OverlapMultiByChannel` | C++ のみ(`PhysicsWorld::CastRay`・`PhysicsQueryScene::CastRay/CastBox`) | — | C# 単体テストで各クエリの命中位置・法線・Body が期待どおり |
| P0-02 | クエリ用の加速構造(線形走査 → BVH)。**AI 検証基盤の前提にしない**(先に線形走査で計測) | `PhysicsQueryScene` | Chaos の AABB Tree | 線形走査 | P0-14 | ボディ 1000 個でのクエリ時間を計測して記録。導入後は同じクエリ集合で結果(順序含む)が線形走査と同値+更新コストの比較 |
| P0-03 | 衝突チャネル(プロジェクト設定でビット定義・クエリごとのマスク) | `Collision.md`・プロジェクト設定 | Collision Channel / Object Type / Collision Preset(Block / Overlap / Ignore) | Static / Moving / Query の固定 3 種 | P0-01 | 「金網」レイヤーを人は Block、イカ・弾は Ignore になることをテストで確認 |
| P0-04 | キャラ移動 API の拡張(3 軸速度・重力の上書き・Up の変更・形状切替・地面の法線/Body) | `PhysicsCharacter` / `Character.cs` | CharacterMovementComponent の `Velocity`・`GravityScale`・`SetMovementMode(Custom)`・カプセルのサイズ変更(Crouch)。※Zen は「解くだけ」で、モードは C# | `SetMoveVelocity`(水平のみ)・`Jump`・`TryGetGroundState` | — | 壁法線を Up にして壁に沿って登れる/形状を 1.45 m ⇄ 0.55 m に切り替えられることをテストで確認 |
| P0-05 | 接触/重なりイベント(センサーの入る・出る・当たる) | `PhysicsIntegration` → C# | `OnComponentBeginOverlap` / `EndOverlap` / `OnComponentHit` | 無し(`Collision.md` §6 で後回し) | P0-01 | センサーの入る/出るが C# で 1 回ずつ届くテスト |
| P0-06 | ゲームシミュレーションの固定ステップ化(simulation tick)。描画補間は別条件(P0-06b) | `WorldGameClock`(tick カウンタ)・TickScheduler | `-FixedTimeStep`・Async Physics Tick(UE は基本は可変 dt) | Pause/Step の Step 幅=固定刻みはある。tick カウンタ・更新順の固定は未 | — | `GameVerificationLoop.md` §2.3: `game.reset` → `game.step 120` → `game.state` を 2 回でハッシュ一致(同一ビルド・同一環境)。固定 dt だけでなく入力適用順・更新順・乱数・ロードを固定(同 §6) |
| P0-07 | シード付き乱数ストリーム(PCG32・名前で識別。ゲームプレイ用 / 見た目用に分離) | `ZenManaged/ZnRandom`(新) | `FRandomStream` | 無し | — | 同じシードで同じ列。**見た目側の呼び出し回数を変えてもゲームプレイ側の列とハッシュが変わらない**(`GameVerificationLoop.md` §6.2) |
| P0-08 | ゲーム状態の問い合わせ `game.state` / `game.hash`(tick 終了時点の一貫したスナップショット。安定キー・並び順・表記を固定。`[Inspectable]`=観測、`[SimState]`=ハッシュ対象) | Operations + C# の `[Inspectable]` / `[SimState]`(新) | Gameplay Debugger・Automation から GameState を読む | 無し | P0-13 | CLI で JSON が返り `tick` が要求どおり。`[Inspectable]` を足してもハッシュが変わらない(`GameVerificationLoop.md` §5) |
| P0-09 | 入力の注入・記録・再生 `input.inject` / `input.record` / `input.replay`(**アクション単位・適用 tick 指定**) | `PlayerInput` の注入表 + Operations | Enhanced Input の `InjectInputForAction`・Automation の入力シミュレーション・Replay | 無し | P0-13 | 指定 tick で Pressed になる。記録したテープの再生で P0-06 と同じハッシュ(`GameVerificationLoop.md` §4)。マッピングのテストは InputTests |
| P0-10 | ヘッドレス実行 `--headless --seed=S --ticks=N --json`(N は描画フレームでなく **simulation tick**。通常プレイと同じ経路・門が開いてから数える) | `Zen-Entry` + Null RHI | `-nullrhi -unattended -ExecCmds`・Gauntlet | `--exit-frame` はあるが描画フレーム基準。Null RHI の起動引数は無い | P0-13, P0-07 | 描画なしで N tick 走って終了コードと JSON を返し、PIE と同じハッシュ(`GameVerificationLoop.md` §7.2) |
| P0-11 | プレイテスト・シナリオ(C# `[PlayTest]` → `playtest.run` → JSON → 基準値と比較。**不一致は最初に異なった tick・Entity・値・期待/実測を出す**。基準値の更新 `playtest.baseline` は実行と分ける) | `ZenManaged/PlayTest`(新)・`Docs/Baselines/PlayTest` | Functional Testing(`AFunctionalTest`)・Automation Spec・Gauntlet | 無し | P0-08, P0-09 | 「加速して 90% 速度に達する tick」が基準値との差で合否を出し、失敗の理由が JSON にある(`GameVerificationLoop.md` §9) |
| P0-12 | データ資産の読み書き `assets.describe`(項目・型・制約・既定値・現在値)/ `assets.get` / `assets.set`(**validated → applied → undo → saved → reloaded のどこまで完了したかを返す**。書き込みの所有者はエディタ優先) | Operations + `ScriptDataTypes` | Python の `set_editor_property` | 作成はできる(`assets.create`)が値の読み書きが無い | — | 前倒し(AI の改善ループに必要)。CLI で ScriptData の値を変え、変更前後の値と段階が返り、次の `game.reset` で反映される(`GameVerificationLoop.md` §8)。エディタ起動中の CLI 書き込みがエディタへ委譲される |
| P0-13 | 実行の境界 `game.reset`(レベル・Experience・seed から開始し準備完了=門が開くまで待って tick 0 で停止)/ `game.step N`(正確に N tick 進めて返す)/ `game.pause` / `game.resume` | `WorldGameClock` + Operations(`RuntimeOperationMsg` でランタイム委譲) | PIE の再生+Frame Skip を API 化したもの(相当物は無し) | Pause/Step・予約 Pause はある。tick 番号・reset・要求/応答の委譲は無い | — | `game.step 1`×120 と `game.step 120`×1 で同じ tick・同じハッシュ。`game.reset` 直後の tick が 0(`GameVerificationLoop.md` §2〜§3) |
| P0-14 | 物理 API の契約: 命中順・開始時重なり・無視対象・Body⇔Entity/コライダー対応(P0-01)、形状切替が阻まれた場合(P0-04)、コライダー組ごとのイベントと破棄時の Exit(P0-05) | `Collision.md` へ写す | Trace の `bReturnPhysicalMaterial`/`bIgnoreSelf`・`bStartPenetrating`・`EndOverlap` on destroy | 未定 | — | 各契約にテストがあり、P0-01/04/05 の API がこの契約に従う(`GameVerificationLoop.md` §10)。BVH(P0-02)は前提にせず、導入時は線形走査との同値性を比較 |

### 9.3 P1 塗り(SurfacePaint)

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P1-01 | 塗り用 UV の cook 生成(xatlas・専用 UV チャンネル) | `MeshCook` | Generate Lightmap UVs と同種 | `Thirdparty/xatlas` はあるが未使用 | — | 塗れる指定のメッシュに重なりの無い UV が付く(テストで重なりゼロ) |
| P1-02 | レベル単位の塗りアトラスのパック(目標 px/m・入らなければ密度を下げる・8 texel 余白) | レベルの cook | ライトマップのアトラス化 | 無し | P1-01 | 密度・使用率がログに出て、チャート同士が余白を割らない |
| P1-03 | 被覆格子(0.25 m セル: 位置・法線・面積・集計対象・埋没)の焼き込みと実行時の保持 | `SurfacePaint`(新) | 無し(自前)。感覚として Landscape の Weightmap を CPU で持つようなもの | 無し | P1-02 | セル数・集計対象の面積がシーンの床面積と一致 |
| P1-04 | スプラット(CPU): 形状関数で owner を更新し、得た m² を返す | `SurfacePaint` | 無し | 無し | P1-03 | 形状関数の C++ / Slang **golden テスト**一致 |
| P1-05 | スプラット(GPU): 塗り UV 空間へのラスタライズ・被覆 MAX / チーム over / 乾燥の減算 | Renderer の Feature + RenderGraph パス | Draw Material to Render Target(Canvas)を RDG のパスで | 無し | P1-02, P1-04 | 同じイベント列で CPU 格子と GPU アトラスの読み戻しの一致率 ≥ 99% |
| P1-06 | 被覆クエリ(`Sample` / `RegionStats` / `Coverage` / `Version`)+レイのヒットからセルを引く | `SurfacePaint` + C# | 無し | 無し | P1-04, P0-01 | 撃った位置の `Sample` が自チームを返す C# テスト |
| P1-07 | マテリアルグラフの「塗りレイヤー」ノード(アトラスを塗り UV で読む) | `ZenEditor.Material` | Material Function+2 本目の UV での Texture Sample | 無し | P1-05 | スクリーンショット比較で塗った場所に色が出る |
| P1-08 | クリアコートの Shading Model | Renderer / マテリアル | Clear Coat Shading Model | 無し(Default / Subsurface / Foliage のみ) | — | 解析リファレンスとの比較テスト |
| P1-09 | 実行時にマテリアルの値を変える C# API(チーム色など) | Renderer + `ZenManaged` | Dynamic Material Instance(`SetVectorParameterValue`)/ Material Parameter Collection | MIC 相当の資産のみ | — | C# から色を変えて次フレームの画面に反映 |
| P1-10 | 面の揺らぎ入力(波紋 24 件・泳者 4 人の固定長の表をシェーダへ) | Renderer | Material Parameter Collection に配列を流すのに近い | 無し | P1-07 | 波紋の表がシェーダに届き、撮影で確認 |
| P1-11 | マテリアルグラフをテキストで生成する操作 `material.create-graph` | Operations | Python の `MaterialEditingLibrary` | 無し | — | CLI で作ったグラフが cook を通る |

### 9.4 P2 遊べる 1 人用

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P2-01 | ブロックアウトのブラシ(箱・斜面・ベベル幅)→ メッシュ・衝突・塗り UV を cook で生成 | `Blockout`(新) | BSP Brush / Modeling Mode の Cube・Stairs / Geometry Script | 無し | P1-01 | ブラシを置くと歩けて塗れる |
| P2-02 | 点対称ツール(半分 → 180° 回転で複製)と差分検出 | エディタ + テスト | Modeling Mode の Mirror | 無し | P2-01 | 両陣営の形状の差分がゼロであることをテストで確認 |
| P2-03 | 実行時の手続きメッシュ C# API | Renderer + `ZenManaged` | ProceduralMeshComponent / DynamicMeshComponent | 無し | — | C# で作った箱が描画され、衝突も付けられる |
| P2-04 | レベル記述(箱と斜面のリスト)を CLI で流し込む `level.build-blockout` | Operations | Python Editor Scripting / Editor Utility | 無し | P2-01 | JSON からレベルが作られ、`scene.dump` で中身を確認できる |
| P2-05 | バッチ掃引クエリ(線分 × 世界、線分 × ゲームが渡すカプセル配列) | `Physics` + C# | Async Trace / Sweep をまとめて投げる | 無し | P0-01, P0-02 | 弾 500 発 / フレームのコストを計測して記録 |
| P2-06 | 型付きゲームメッセージと記録 `game.events --since` | `ZenManaged` ライブラリ + Operations | Lyra の Gameplay Message Subsystem | 無し | P0-08 | 発行したメッセージが CLI で読める |
| P2-07 | 試合(Match)とチーム: 状態・残り時間・リスポーン待ち・スポーン無敵・結果集計 | `GameFramework.md` §11 → C# | GameMode の MatchState(WaitingToStart / InProgress / WaitingPostMatch)・GameState・PlayerState のチーム | Match・チームは後回し扱い | P2-06 | ヘッドレスで試合が始まって終わり、結果が `game.state` に出る |
| P2-08 | C# から UI を動かす(UiFramework F4: ViewModel) | `Ui` / `UiCore` + `ZenManaged` | UMG + MVVM(Model View ViewModel プラグイン) | F1(画面スタック)まで | — | C# の値変更が HUD の表示に反映される |
| P2-09 | 三人称カメラの基本(ブームの衝突・エイムの向き = カメラの向き) | ZnCamera パッケージ(新) | SpringArmComponent(`bDoCollisionTest`・`ProbeSize`) | 設計のみ(サンプルのカメラは衝突無し) | P0-01 | 壁際でカメラが壁を抜けないことをシナリオで確認 |
| P2-10 | ヘッドレスでの FBX / glTF 取り込み | `assets.import` | Interchange / Python の `AssetImportTask` | エディタが無いと失敗する | — | CLI だけで取り込めて cook できる |

### 9.5 P3 Bot

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P3-01 | ナビメッシュの cook(Recast / Detour 導入) | `Navigation`(新) | NavMesh(RecastNavMesh)+NavMeshBoundsVolume | 無し | P2-01 | テストレベルで経路が引ける |
| P3-02 | オフメッシュ辺の自動生成(ジャンプ 0.5〜1.25 m・飛び降り −3.4 m まで) | `Navigation` | NavLinkProxy / Smart Link(UE は手置きが基本) | 無し | P3-01 | 段差を越える経路が出る |
| P3-03 | 動的なエリアコスト(塗りの被覆に応じたコストをゲームが与える) | `Navigation` + C# | NavArea / Navigation Query Filter | 無し | P3-01, P1-06 | 敵インクを避ける経路になることをテストで確認 |
| P3-04 | 経路追従(先読み・詰まったときの回復) | C# ライブラリ | PathFollowingComponent / `AIController::MoveTo` | 無し | P3-01 | 詰まり回復のシナリオが通る |
| P3-05 | ユーティリティ AI の骨組み(候補点のサンプリングとスコア付け) | C# ライブラリ | Behavior Tree / StateTree+EQS(スコア付けは EQS が近い) | 無し | P1-06 | 「塗る / 戦う / 補給 / 退避」の切替をログで確認 |
| P3-06 | オートパイロット(自キャラに Bot を挿す) | GameRules / Possess | AIController で Possess | 無し | P3-05, P0-11 | 8 人 Bot 戦がヘッドレスで最後まで回る |

### 9.6 P4 音

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P4-01 | 出力デバイスとミックスグラフ | `Audio`(新) | Audio Mixer | 無し | — | サイン波が鳴り、ヘッドレスではファイルに書き出せる |
| P4-02 | バスとバスのエフェクト(コンプ・リミッタ・リバーブへのセンド) | `Audio` | Submix / Submix Effect / Audio Bus | 無し | P4-01 | 書き出した波形のピークがリミッタ値以下 |
| P4-03 | 3D 定位・距離減衰・リスナー(ビューに付ける) | `Audio` + CameraDirector | Attenuation Settings / Audio Listener | 無し | P4-01 | 左右の音量差がテストで期待どおり |
| P4-04 | ボイス管理(名前ごとの上限・盗み・優先度・ピッチの揺らぎ) | `Audio` | Sound Concurrency / Max Channels | 無し | P4-01 | 上限を超えた発音が盗まれることをテストで確認 |
| P4-05 | 音のイベント資産(何を・どのバスで・どの制限で鳴らすか) | `Audio` + 資産 | Sound Cue / Sound Class / MetaSound Source | 無し | P4-02〜04 | C# から名前で鳴らせる |
| P4-06 | 手続き合成レシピ(エンベロープ・スイープ・ノイズ・フィルタをテキストで) | `Audio` + 資産 | MetaSounds | 無し | P4-05 | テキストのレシピから SE が生成・書き出しされる |
| P4-07 | ダッキング | `Audio` | Sound Class Mix / Submix のサイドチェイン | 無し | P4-02 | 書き出し波形で音楽が下がることを確認 |
| P4-08 | 音楽のシーケンサ(小節境界での切替・強度で層を重ねる) | `Audio` | Quartz(拍同期)+MetaSounds | 無し | P4-06 | 切替が小節の頭に揃う |

### 9.7 P5 仕上げ

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P5-01 | 2 ボーン IK(接地・両手持ち) | `Animation` | Two Bone IK / Foot IK / Control Rig | C++ 済(`AnimationLayersIk.md`。C# 未・実素材での撮影未) | — | 斜面で足が地面に付く(撮影+数値) |
| P5-02 | レイヤーとボーンマスク(上半身だけ別のアニメ) | `Animation` | Layered Blend per Bone / Anim Slot | 無し(`BlendPoses` のみ) | — | 走りながら上半身で撃つ |
| P5-03 | エイムオフセット(ピッチ・ヨー) | `Animation` | Aim Offset | 無し | P5-02 | エイムの角度に上半身が追従 |
| P5-04 | バネ骨(髪・タンク) | `Animation` | AnimDynamics / Spring Controller | 無し | — | 急停止で揺れが減衰する |
| P5-05 | C# から毎フレームの手続きポーズを書き込む口 | `Animation` + C# | Control Rig / Modify Bone | 無し | — | C# で骨を回した結果が描画に出る |
| P5-06 | ルートモーションの適用 | `AnimPlayback` | Root Motion | cook 時に抽出のみ | — | ルートモーションのクリップで移動量が一致 |
| P5-07 | カメラの仕上げ(柔らかい衝突・揺れ・FOV の演出) | ZnCamera | Camera Modifier / Camera Shake / Camera Lag | 無し | P2-09 | カメラの揺れの計測値が基準内 |
| P5-08 | ミニマップ(真上からの 2 つ目のビューを UI に合成+被覆格子の画像化) | Renderer + `UiViewportSlot` | SceneCapture2D + Render Target を UMG に | 無し | P2-08, P1-03 | 撮影でミニマップに塗りが出る |
| P5-09 | VFX の「着地」を C# に返す口 | EffectSystem | Niagara の Collision Event → Blueprint(Export Particle Data) | GPU 内の Channel のみ | — | 着地の通知が C# に届く |
| P5-10 | 動的解像度 | Renderer | Dynamic Resolution(`r.DynamicRes.*`) | 無し(`r.RenderScale` は手動) | — | GPU 負荷を上げると内部解像度が下がる |
| P5-11 | ゲームパッドのグリフ・カーソルの固定/非表示 | `Input` / UI | CommonUI の入力グリフ / Input Mode・`SetShowMouseCursor` | 無し | P2-08 | 入力機器に応じて表示が変わる |

### 9.8 P6 ネットワーク

| ID | 機能 | Zen の置き場所 | UE で言うと | 現状 | 依存 | 完了の判定 |
|---|---|---|---|---|---|---|
| P6-01 | トランスポート(UDP・信頼 / 非信頼チャネル) | `Net` 拡張 | NetDriver / IpNetDriver | エディタ連携の TCP のみ | — | ローカル 2 プロセスで疎通 |
| P6-02 | 状態とイベントの複製 | `Net` + C# | Replication(Replicated プロパティ・RPC・Iris) | 無し | P6-01 | 8 人の位置と HP が同期 |
| P6-03 | クライアント予測と巻き戻し(キャラ移動) | `Net` + `PhysicsCharacter` | CharacterMovement の予測・補正 / Mover / Network Prediction | 無し(`PhysicsCharacter` は純関数として作ってある) | P6-02, P0-06 | 遅延 100 ms で補正のずれが基準内 |
| P6-04 | ラグ補償(ヒット判定の巻き戻し) | C# + P2-05 | 標準機能は無し(サーバー側の巻き戻しを自前で) | 無し | P6-03 | 遅延ありで当たり判定が一致 |
| P6-05 | 塗りのイベント複製と途中参加のスナップショット | `SurfacePaint` + `Net` | 無し(自前)。差分複製は FastArraySerializer が近い | 無し | P6-02, P1-04 | 途中参加で被覆格子が一致 |
| P6-06 | 専用サーバーの構成(描画を外したビルド) | ビルド構成 | Dedicated Server ターゲット | `Collision.md` D3 の言及のみ | P6-02 | 描画なしのサーバーで試合が完走 |
| P6-07 | セッションとマッチメイキング | 外部サービス連携 | Online Subsystem / Sessions | 無し | P6-06 | 対象外にする可能性あり(着手時に判断) |

## 10. 実装状況

未着手。P0 から始める。

- 2026-09-27: P0 の契約を `GameVerificationLoop.md` に定めた(P0-06〜P0-12 の完了条件を改訂、P0-13/P0-14 を追加、P0-02 は前提から外す)。実装順は同書 §11(reset→step→state を先に通す)。§9 の各 ID の「状態」を更新していく。
