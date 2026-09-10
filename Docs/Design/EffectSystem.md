# Zen エフェクトシステム(VFX)設計

作成: 2026-08-22
方針: **概念モデルは Niagara、実装形態は「グラフ→compute 直コンパイル」**(Unity VFX Graph 型)。
Zen には既に「グラフ→Slang→DXIL を cook で焼き、ランタイムは生成物を実行するだけ」という
マテリアルエディタの成立済み経路があり、エフェクトはその第2の適用先として作る。

参照ポリシー: 他エンジンは公開ドキュメント・講演資料レベルの概念参照に留める(ソースは読まない)。
コード・コメント内での製品名比較は既存ポリシー通り禁止。

---

## 1. 何を参考にし、何を採らないか(結論)

**採る(Niagara の概念モデル)**
1. **System > Emitter > Module スタック**の3層。System がエミッタ群と寿命を束ね、
   Emitter がシミュレーション単位、Module が処理の合成単位。
2. **ステージ別モジュールスタック**: Spawn / ParticleInit / ParticleUpdate / Output。
   スタックは上から順に適用される純粋なデータ変換列として扱う。
3. **名前空間付きパラメータ**: `System.` / `Emitter.` / `Particle.` / `User.`。
   特に `User.*` はゲームコードへ公開する唯一の面(後述 §5)。
4. スタック UI(縦一列にモジュールを積む編集画面)。グラフより日常編集の効率が高い。

**採らない(Niagara の実装形態)**
1. **VM / バイトコード実行系**。CPU シミュレーションごと不採用。Zen は bindless +
   indirect + RenderGraph が既に土台であり、GPU sim 一本で開始する。
2. **Data Interface の汎化機構**。必要になった具体機能(depth 衝突など)を組み込みで足す。
3. Scalability / Significance 管理。需要の実証まで作らない。
4. イベント/Attribute Reader の第一級化は M3 以降(§7)。

理由: Niagara の複雑さの大半は「CPU/GPU 両対応 VM」と「何でも刺さる拡張点」から来ており、
pre-1.0 の Zen が背負う必然がない。一方で System/Emitter/Stack/名前空間という**語彙**は
編集体験とアセット互換の骨格として最良で、ここだけ借りる。

---

## 2. アセットモデル

- **EffectAsset**(仮 magic `ZEFX`)1個 = System。ZTFS v2 で編集(C# のみ書く)、
  cook で ZPRB product 化。既存アセット規約(source+relocatable product)に従う。
- System = `TArray<EmitterDesc>` + System パラメータ既定値 + User パラメータ schema。
- EmitterDesc = ステージ別モジュールスタック + 描画設定(Renderer 種別・マテリアル/テクスチャ参照
  `TResourcePtr`)+ 容量(最大パーティクル数=**cook 時固定**)。
- **Module** = 2形態:
  - 組み込みブロック(SpawnRate/Burst/InitVelocity/Gravity/Drag/ColorOverLife/SizeOverLife…)。
    パラメータ付きの既製 Slang 断片。まずこれだけで M0〜M1 を成立させる。
  - グラフモジュール(M2): Nodify ノードグラフ→Slang 断片生成。マテリアルエディタの
    ノード→Slang 変換基盤を共有ライブラリ化して再利用する。

### Cook(EffectCooker, C#)

マテリアル cook と同形。エミッタ×ステージごとに:
1. スタック内モジュールの Slang 断片を1本の compute カーネルへ**融合**(Init と Update は
   それぞれ 1 dispatch)。
2. 使用されている Particle 属性を収集し、**SoA レイアウトを cook 時に確定**
  (使わない属性はバッファ自体を作らない)。
3. パラメータブロック(System/Emitter 名前空間)の CB レイアウト確定。
   ※生成 CB は 16B 整列ミラー必須(マテリアル cook で踏んだ既知の罠)。
4. Slang→DXIL を znasset bulk へ焼く。User schema は product メタとして出力。

---

## 3. ランタイム構成

既存の保持型バインディングに従う:

- **VfxComponent**(Engine): アセット参照+再生既定値のみ。再生 API は持たない
  (AnimationComponent と同じ分離)。
- **RenderSceneBinder** が VfxComponent → **VfxFeature**(`IRenderFeature`)へ結線。
  GPU 実体(パーティクルバッファ群)は RenderSystem 側所有・Guid+世代キー。
- ホットリロードは既存の binder 単一入口の無効化経路に乗せる(メッシュで成立済み)。

### GPU シミュレーション(全 emitter 共通の骨格)

per-emitter 常駐バッファ(全部 RAW = `RWByteAddressBuffer`、既知の制約):
- 属性 SoA バッファ群(cook が決めたレイアウト)
- alive リスト ×2(ping-pong)+ dead フリーリスト + カウンタ
- indirect dispatch / indirect draw 引数バッファ

フレームの RenderGraph パス列:
1. **SpawnSetup**(CPU): spawn 数決定(rate 積分+burst)、push 定数で渡す
2. **Init dispatch**: dead リストから確保→Init カーネル
3. **Update dispatch**(indirect): Update カーネル、寿命切れは dead へ返却、
   生存者を新 alive リストへ compact(カーネル内で兼ねる)
4. **Draw indirect**: alive カウントから引数を書く

sim 結果はセーブ/シリアライズ非対象(GPU-only の揮発状態)。

### 描画

- **M1 は unlit の additive / alpha blend スプライトのみ**。ビルボード展開は頂点シェーダで
  alive リスト参照の非インデックス DrawIndirect(meshlet 経路と同じ形)。
- 合成位置: ライティング後・TAA 前の HDR へ。**エンジンに透明パスがまだ無いため、
  `Translucency` DrawListTag とパスの新設が本設計の前提工事**(§7 M0)。
- SceneDepth 読みでソフトパーティクル(フェード)。ソートは当面 emitter 単位
  (per-particle ソートは後回し。additive 主体なら実害が小さい)。
- Ribbon / Mesh renderer、lit パーティクルは M3。

---

## 4. パラメータと C# 境界

gameplay-scripting-model の原則(engine=契約 / C#=ロジック)に従い、
**ロジックはエフェクト側に持たせない**。Niagara のようにエミッタ内でゲーム状態を
読む方向はやらず、C# が `User.*` を書く一方向:

```
VfxHandle  Spawn(Entity entity, AssetRef effect);            // component 経由が基本
void       SetUserParam(VfxHandle h, NameHash name, ...);    // float/vec/color/bool
void       Stop(VfxHandle h, VfxStopMode mode);              // Kill / CompleteAndFade
```

`User.*` は cook 出力 schema → ZenComponentGen と同じ経路で**型付き struct** を生成し、
文字列引きはエディタ/デバッグ用に限る。interop はマテリアルインスタンスの前例に同形。

---

## 5. エディタ

新規モジュール **ZenEditor.EffectEditor**(`[EditorModule]` 自己登録・1機能1モジュール)。

- **ドキュメント**: `IEditorTabDocument` 実装で EditorTabWindow に自動配線。
- **画面構成**: 左=エミッタ列+ステージ別**スタックパネル**(モジュールの追加/並べ替え/有効化)、
  中=プレビュー、右=選択モジュールの PropertyGrid(ConfigReflector 系再利用)。
  グラフモジュール編集(M2)はマテリアルエディタ同様 Nodify を別タブで。
- **Color over Life 等のランプ**: `ZenEditor.Controls` の `ColorGradientEditor`(帯 = `ColorGradientRamp`、
  モデル = `ColorGradient`: 色(RGB)/不透明度(A)の独立ストップ列・線形/ステップ・Snapshot/Restore で Undo)。
  cook 時は CurveSet(Color)へ写像(R/G/B は色ストップの位置を共有キー、A は不透明度ストップ)。
- **プレビュー**: PreviewSessionSubsystem + RenderViewSettings(mesh preview と同形)。
  再生/一時停止/再始動+シミュレーション時刻スクラブは「再始動+早送り」で近似
  (決定論スクラブは追わない)。
- **ライブ編集**: パラメータ変更は IPC(ZPRB)で LWW 送信=re-cook なしで即反映。
  スタック構造の変更は re-cook→ホットリロード(バックグラウンド cook、数百 ms 目標)。
- サムネイル: 既存のランタイム窓なし描画→IPC→JPEG 経路に「n 秒シーク後 1 フレーム」で乗せる。

---

## 6. 未決定(実装前に決める)

1. ~~Translucency パスの設計~~ → **確定: Docs/Design/TranslucencyPass.md**(2026-08-22)。
   VfxFeature は Translucent リストへ DrawIndirect packet を提出するだけ(同 §6)。
2. 容量固定の運用(cook 時固定 vs 実行時 CVar 上限)。まず cook 時固定で開始。
3. バウンディング: GPU sim の AABB を CPU culling へ返す readback はやらず、
   **エディタ指定の固定 bounds** で開始(Niagara の Fixed Bounds 相当)。

---

## 7. フェーズ

- **M0 — 土台**: Translucency パス新設。EffectAsset+EffectCooker(組み込みモジュールのみ・
  グラフなし)。VfxFeature+GPU sim 骨格+additive スプライト。コンソール `vfx.spawn` で実機確認。
- **M1 — エディタ**: スタック UI+プレビュー+ライブパラメータ+ホットリロード。
- **M2 — グラフ**: ノード→Slang 共有基盤化、グラフモジュール、`User.*` C# 型付き公開。
- **M3 — 表現力**: Ribbon/Mesh renderer、ソフトパーティクル改善、lit、death イベント→子 emitter。
- **M4 — 運用**: culling/LOD/予算、per-particle ソート、必要になった時点の Data Interface 相当。
