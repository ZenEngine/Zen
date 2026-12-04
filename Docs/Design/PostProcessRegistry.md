# PostProcessRegistry 設計

作成: 2026-09-21。改訂: 2026-09-22(議論の結果を本文へ反映。以前の版の X-macro / 属性 / 操作表 / パラメータ ID / 世代管理は全て不採用)。
状態: **§1〜§6 は実装済み(2026-09-22)、§7 は未決**。Volume の形状・合成順・保存の契約は `PostProcessVolume.md` が正。

**目的**: 全ポストプロセスの設定を「同じ形の値 struct」に揃え、Volume / カメラ / 既定値を同じ手順で合成し、
描画は同期点で確定した不変の解決結果だけを読む。Effect の追加でエンジンの集約 struct を触らない。

## 1. Params(値型)— 実装済み

```cpp
// Renderer/Public/ZnRenderer/PostProcess/BloomParams.h(1 Effect 1 ファイル。共通形式 = PostProcessParamsCommon.h)
ZNSTRUCT()
struct ZNRENDERER_API BloomParams final
{
    ZEN_REFLECT_BODY_VALUE()
    ZNPROPERTY() bool override_strength : 1 { false };   // 上書きフラグ = override_<項目名> の bool : 1
    ZNPROPERTY() bool override_radius : 1 { false };
    ZNPROPERTY() bool karisAverage{ true };              // 1 バイトの値はフラグの直後(パディング共有)
    ZNPROPERTY() float strength{ 0.04f };
    ZNPROPERTY() float radius{ 0.85f };
    ZNPROPERTY() uint32_t maxMipCount{ 6 };              // フラグなし = 品質(Volume から上書きしない)

    static constexpr void BlendOverridden(BloomParams& dst, const BloomParams& src, float alpha) noexcept; // src のフラグが立った項目だけ
};
```

- Game 側(コンポーネント)と Render 側(Pass の引数)で**同じ struct**。変換なし、代入 1 つで渡る。
- 上書き状態は UE と同じ「項目ごとの bool プロパティ」。1 フラグ = 1 反射プロパティなので Prefab の継承・Revert・
  エディタのチェックボックスがフラグ単位で効く。ビットフィールドは反射が対応済み(`ZEN_REFLECT_BITFIELD`)。
- 補間の意味は `BlendOverridden` の中にコードで書く(`pp::BlendLinear / BlendStep / BlendReciprocal`。`ZnRenderCore/PostProcess/PostProcessBlend.h`)。
- 名前は `XxxParams`(Volume で混ぜられる値。構成を表す `RenderViewSettings` は Settings のまま)。
- 置き場所は **Pass と同じ Renderer の Public**(O3DE の `BloomSettings` = Atom Feature/Common と同じ)。RenderCore は描画基盤(UE の RenderCore と同じ守備範囲)なので置かない。
- 実装済み 6 型(全て Renderer): Bloom / AutoExposure / Tonemap / Exposure / DepthOfField / MotionBlur。`RenderViewSettings` から PP のメンバは消えた。

## 2. Effect コンポーネント — 実装済み

```cpp
// RenderIntegration/Public/ZnRenderIntegration/PostProcess/BloomEffect.h
ZNCLASS(DisallowMultiple)
class BloomEffect final : public PostProcessEffectComponent   // 基底 = { bool _active } だけ
{
    ZNPROPERTY() BloomParams _params{};
};
```

- 1 Effect = 1 コンポーネント。異種 Effect の入れ物は Entity のコンポーネントリスト(多相リストを新設しない。O3DE / Bevy と同じ)。
- **紐づけは同じ Entity**。`PostProcessVolume` と同居 → その Volume のレイヤ、`CameraComponent` と同居 → そのカメラのレイヤ。
  Effect は「どちら用か」を持たない。アンカーの無い Effect は何もしない(エディタで警告)。
- 置き場所は橋の層 RenderIntegration(Renderer の Params を持つため。O3DE の AtomLyIntegration)。`PostProcessVolume`(形状・Priority・Weight。Params を持たない)は Engine。
- `_active=false` = このブロックは合成に参加しない(下位がそのまま通る)。値側には ON/OFF が無い: 効果の強さは連続値
  (Bloom `strength` / DOF・MB `amount`。中立値 0 = 積まない)で、「ここでは切る」は Override 付きで 0 を主張する(2026-09-22 に `enabled` を廃止)。
- 実装済み: Bloom / AutoExposure。DOF / MotionBlur / Exposure の Effect コンポーネントは §6 と一緒に足す。

## 3. 反射・スキーマ — 実装済み

Renderer / RenderIntegration で HeaderTool を有効化。`schema.json` に Params(フラグは `Bool` + 既定値)と Effect(`_params:Struct`)が出る。
エディタは反射で入れ子 struct を展開し、SceneSync は名前キーで再帰適用するので、値の編集には追加コード不要。
チェックボックスを値の行に埋め込む表示は `IDetailCustomization` 1 つ(後段)。

## 4. 縮小した登録簿(決定事項)

以前の版にあった 正典名 / EffectId / Field ID / assign / isActive / gate / 世代 / 解除 / RAII / 属性 / 操作表 は**全て不採用**。
残るのは「型」と「合成関数」だけで、それも `Register<T>()` がテンプレートで生成する。

```cpp
struct PostProcessEffectDesc final
{
    const TypeInfo* type{ nullptr };                                   // 名前・ID・size/align・construct/destroy・fields はここから
    void (*blend)(void* dst, const void* src, float alpha){ nullptr }; // → T::BlendOverridden
};
```

- 組み込みは**登録簿の構築時**(`PostProcessRegistry::Get()` の初回)に入る(2026-10-07 変更。以前は `RenderSystem` / `RenderPipeline`
  の生成時に `RegisterDefaultPostProcessEffects()` を呼んでいて、それより前に作った Snapshot が使えない見えない順序依存があった)。
  プラグインは `StartupModule` で `Register<T>()` 1 行 = Bevy の `add_plugins`。`RegisterDefaultPostProcessEffects()` は
  `ResetForTests` で空にした登録簿を戻すテスト用に残す(冪等)。
- Snapshot の作成より後の `Register` は受け付けて警告する(以前は拒否)。作成済みの Snapshot は構築した slot 数(`_slotCount`)だけを持ち、
  後から足された型は `Reset` するまで持たない(`TryGet` = null / `Edit` = false)。slot は追加だけなので既存の slot は壊れない。
  解除・世代なし(native の実行中 unload 経路が無い。Live++ でも不要)。
- 同じ型の再登録は no-op(冪等)。slot 順は typeId 昇順(登録順 = DLL ロード順に依存しない)。
- concept で形を縛る(継承は使わない):
  `PostProcessParams<T>` = `ReflectedStruct<T>` + 既定構築可 + `T::BlendOverridden(T&, const T&, float)` + `T::IsActive() -> bool`。
  `IsActive()` は「解決済みの値でパスを積む意味があるか」を Effect ごとの表現差(`amount > 0` / `strength > 0` / 常に真)を隠して答える。
  記述子には載せない(ノードは実際の型で読むので直接呼べる)。

## 5. Snapshot と結線 — 実装済み

### 5-1. 置き場所

| 部品 | 場所 | 理由 |
|---|---|---|
| `PostProcessRegistry`(型一覧 + blend)/ `PostProcessSnapshot`(解決結果の値)/ `Defaults()` / `RegisterDefaultPostProcessEffects()` | **Renderer Public** `ZnRenderer/PostProcess/` | Params と同じモジュール。ノードが読む。RenderCore には前方宣言ポインタ以外を置かない |
| `ExposureParams / DepthOfFieldParams / MotionBlurParams`、`PostProcessBlend.h` | Renderer(RenderCore から移す) | `RenderViewSettings` から PP の 3 メンバを削除する |
| view 基底 | **view の持ち主**(プレビュー窓 / サムネイルが `PostProcessSnapshot` を持つ)。`ViewportContext::SetPostProcessBase` でポインタを関連付ける | Engine は Renderer の Params を持てない(前方宣言のポインタだけ)。真実はゲーム側。描画へは毎フレームの入力 `PostProcessFramePacket` として写しが届く |
| 解決結果(`postProcess`) | `ViewState`(Renderer。ViewportId ごと) | 描画側が毎フレーム組み直す。基底は持ち越さない |
| Volume / カメラ層の収集 | RenderIntegration(§6) | Engine から RenderScene の中身は見えない |

### 5-2. 型

```cpp
struct PostProcessEffectDesc final { const TypeInfo* type; void (*blend)(void*, const void*, float); uint32_t offset; };

class PostProcessRegistry final          // プロセスに 1 つ。組み込みは構築時。Snapshot 作成後の登録は警告(作成済みは持たない)
{
    template<PostProcessParams T> void Register();       // 同型は no-op。offset を採番
    Span<const PostProcessEffectDesc> Effects() const;
    int32_t SlotOf(const TypeInfo&) const;               // 未登録 = -1
};

class PostProcessSnapshot final          // 登録型ごとの Params を 1 バッファに持つ値の器。コピー禁止・ムーブ可
{
    PostProcessSnapshot();                               // 作った時点で全 slot が T{}(半構築の状態は無い)
    void Reset();                                        // 全 slot を T{}(登録既定値)へ戻す(その時点の登録で組み直す)
    void Blend(int32_t slot, const void* params, float alpha);   // レイヤ 1 段(src のフラグが立った項目だけ)
    void BlendAll(const PostProcessSnapshot& layer, float alpha); // 全 slot
    template<T> const T& Get() const;  template<T> const T* TryGet() const;
    template<T> void Edit(F&& fn);                       // 基底を書くための型付き編集口(fn(T&))
    static const PostProcessSnapshot& Defaults();        // Snapshot 未設定の RenderView が読む
};
```

concept `PostProcessParams<T>` = `ReflectedStruct` + 既定構築可 + `BlendOverridden` + `IsActive()`(§4)。

### 5-3. 結線

```text
view の持ち主の基底           … 書き手: サムネイル / プレビュー(Manual 露出)。Override 付きで書く。ViewportContext::SetPostProcessBase で関連付け
    ↓ ExtractFrame(毎フレーム): PostProcessFramePacket へ CopyFrom(入力。基底の無い view には置かない)
    ↓ ViewportRenderer(毎フレーム): viewState.postProcess.Reset(); BlendAll(packet.base, 1)   ← §6 で Volume / カメラ層が間に入る
RenderView::SetPostProcess(&viewState.postProcess)   … RenderCore は前方宣言ポインタだけ
PostProcessOf(view).Get<BloomParams>()               … ノード。未設定 = Defaults()
```

- CVar(`r.DOF 2` の強制値・`r.Bloom 0`)はノード側にそのまま(Snapshot から取った値のローカルコピーに適用)。同期点へ寄せるのは §6 で。
- 有効判定は `params.IsActive() && view.GetSettings().IsShown(flag) && CVar` の 1 つの形に揃える。
- 画像は不変(Bloom / AutoExposure / Tonemap は既定値、Exposure / DOF / MB は基底 = 今 `RenderViewSettings` に書かれている値)。

### 5-4. テスト

- RendererTests(RHI 不要のもの): 同型再登録 no-op、`SlotOf` の未登録 -1、`Reset` 後の `Get<T>` が `T{}`、`Blend` がフラグの項目だけ動く、
  `BlendAll` の合成順(`0 → A:1·α0.5 → B:0·α0.5 = 0.25`)、`Defaults()` が登録既定値、`Edit` が基底に入る、非 POD メンバ(String)の Reset / 破棄。
- 既存のパイプライン系・AutoExposure・Tonemap のテストが画像不変で通ること。

## 6. Binder / Volume / カメラ — 実装済み

- **`PostProcessVolume`(Engine)**: `_global` / `_shape`(Sphere|Box)/ `_radius` / `_halfExtents` / `_blendDistance` / `_weight`(Keyable)/ `_priority`。
  `RequireComponent = TransformComponent, DisallowMultiple`。形状の中心・回転・スケールは Transform(スケールは寸法へ畳む)。
- **`CameraComponent`** に `_postProcessWeight`(Keyable)。`CameraState::sourceEntityRaw`(`CameraDirector` が source の Entity で書く。フリーカメラは 0)。
- **`PostProcessVolumeFeature`(Renderer。RenderScene 所有)**: Entity 単位のレコード `{ hasVolume, volume desc, hasCamera, cameraWeight, layer(Snapshot), effectCount }`。
  CPU のみ。`ComputePostProcessVolumeSpatialWeight`(Global = 1 / 内側 = 1 / 外側 = smoothstep(1 - d / blend))。
- **Binder(RenderIntegration `PostProcessBinders.cpp`)**: Volume / Camera / Effect 基底 の 3 つが同じ Entity レコードへ upsert。
  Effect は基底の virtual `ParamsSlot()` / `ApplyTo(layer)`(派生は 2 行)で自分の slot へ Params を代入、`active=false` は `ResetSlot`。
- **`ResolvePostProcess`(Renderer)**: 既定値 → 基底 → Volume 群(`(priority, entityRaw)` 昇順、alpha = weight × 空間重み。Effect の無い Volume は無視)
  → カメラ層(view の出どころ Entity。alpha = cameraWeight)。
- **開発用 CVar は `ApplyDevelopmentPostProcessOverrides`(同期点・1 箇所)だけが読む**(2026-09-22 に統合): r.Bloom 0 → strength 0 /
  r.DOF 0 → amount 0・2 → amount 1 + r.DOF.* / r.DOF.Scatter 0 → scatterThreshold 0 / r.MotionBlur 0 → amount 0・2 → amount 1 + Shutter /
  r.AutoExposure 0 → mode Manual / r.AutoExposure.Compensation → compensationEV に加算。ノードは per-view のショーフラグと `IsActive()` しか見ない
  (キルスイッチも中立値への畳み込みに置き換えた)。r.DOF.DebugView / r.DOF.Temporal は Params ではなくパスの実行 knob なのでノードに残る。
- Effect コンポーネント: Exposure / DepthOfField / MotionBlur / Bloom(RenderIntegration。1 Effect 1 ファイル)。
- **露出は 1 グループ**(2026-09-22。UE Lens▸Exposure / O3DE ExposureControl / HDRP Exposure と同じ): `ExposureParams{ mode, manualEV100,
  compensationEV(Auto でも Manual でも常に効く), min/maxEv100, speedUp/Down, low/highPercentile, 計測レンジ・middleGray(フラグなし) }`。
  旧 `AutoExposureParams` / `TonemapParams`(露出倍率だけ・誰も書けない)/ `AutoExposureEffect` は廃止。`TonemapPass::AddPass` は解決済みの
  線形露出を引数で受ける(トーンマッパーは露出を持たない)。Manual の線形露出 = `ExposureParams::ManualExposure()`(EV100 − 補正 → 計測空間 → ExposureFromEv100)。
- **DOF / MotionBlur は ON/OFF を持たない**(2026-09-22): `enabled`(段差)を強度 `amount`(中立値 0 = 積まない。DOF は CoC の倍率、MB は速度の倍率)に
  置き換え。Effect コンポーネントの既定は `override_amount = true, amount = 1`(付けたら効く。Unity の override 既定と同じ)。Volume の縁で連続に立ち上がる。
- 設計書の当初案から変えた点: Resolve は RenderIntegration ではなく Renderer(Feature と開発用 CVar が Renderer にあるため。RendererTests で World 無しに検証できる)。
- テスト: RendererTests `PostProcessVolumeSpatialWeight` / `PostProcessResolve.*` / `PostProcessVolumeFeature.*`、RenderIntegrationTests `PostProcessBinder.*`。

## 6-1. エディタ: EditCondition / InlineEditConditionToggle — 実装済み

PP 専用のカスタマイズではなく、UE と同じ汎用機能として入れた。
- C++: `ZNPROPERTY(InlineEditConditionToggle)`(bool 専用)/ `ZNPROPERTY(EditCondition = 同じ型の bool フィールド名)`。HeaderTool が検査
  (参照先の存在・bool・自己参照・Toggle の型)。`ReflectedFieldFlags::InlineEditConditionToggle` / `ReflectedField::editCondition` → SchemaDump
  `flags` / `editCondition`。
- エディタ: `PropertyFlags.InlineEditConditionToggle` / `Property.EditCondition`(Meta)。`DetailRowBuilder.ApplyEditConditions` が兄弟行を結ぶ:
  条件 bool が Toggle なら**その行を消して値の行の左にチェックボックス**(`DetailRow.ConditionToggle`)、値の編集子は `IsConditionMet` で有効/無効。
  Toggle でない EditCondition は bool の行を残して有効/無効だけ。条件は同じ親の兄弟に限る。
- Params 4 型(Exposure / DOF / MB / Bloom)の `override_*` に Toggle、値に `EditCondition = override_*`。テスト: ZenEditor.Tests `EditConditionTests`。
  チェックボックスの位置は名前列(名前の左。UE と同じ)。
- C# スクリプト: `[EditCondition("member")]` / `[InlineEditConditionToggle]`(`[ZnProperty]` とは独立の属性)。`SchemaExport` とソースジェネレータの両方が同じ `flags` / `editCondition` を出す。
- 未確認: 実機の見た目(チェックボックスの位置・縮小倍率)。

## 7. 未決

- ~~DOF / MotionBlur の `enabled` → `amount`~~(2026-09-22 実施。§6 参照)。~~露出 3 分割の統合~~(同日実施)。~~開発用 CVar の置き場統一~~(同日実施)。
- 解決結果側のフラグに「誰かが書いた」の意味を持たせるか(`dst.override_x |= src.override_x`。診断ビュー用)。診断を作る段で決める。
- プラグイン Effect の per-view トグル(`ShowFlags` は固定 enum)。UE と同じく「親の `PostProcessing` に従うだけ」で割り切る。
- `ViewMode` は固定 enum のまま(2026-09-22 決定)。プラグインの可視化が要るときは `ViewMode::Custom` 1 項目 + `customViewModeId`(StringId)で中身を選ぶ形で後から開ける(UE の `r.Nanite.Visualize` 方式 / Unity の `SceneView.AddCameraMode` 相当)。
- 汎用化(風・フォグ等の Blendable 設定)。中身に PP 固有の要素は無いが、2 つ目の利用者が出るまで名前と置き場所は動かさない。

## 8. 採らなかった案(理由の要約)

| 案 | 理由 |
|---|---|
| 包み型パラメータ(Unity `VolumeParameter<T>`) | 値の型に編集状態が入り、Pass も GPU 定数変換も `.value` 越しになる。後から外せない |
| フラグ 1 語の enum / uint32 マスク(Flax) | Prefab の継承・Revert がマスク丸ごとの単位になる |
| X-macro(O3DE)/ HeaderTool の Blend 生成 / 属性 + 型消去操作表 | 定義がツールと IDE から見えなくなる / HeaderTool と Core 反射への恒久的な追加 |
| 多相リスト(`$type`)で Effect を並べる | エディタ反射・DetailPanel・codec・applier・Prefab の 5 箇所に対応が要る。コンポーネントリストが既にその性質を持つ |
| 1 つの巨大 struct(UE) | プラグインから Effect を足せない |
| Renderer → Engine 依存(UE) | Renderer のテスト分離と描画中不変の契約を壊す。O3DE / Bevy は Zen と同じ向き |
| Params を RenderCore / 新モジュールへ | RenderCore は描画基盤。Pass と設定は同じモジュールに閉じるのが自然 |
| 値型に共通基底(`ParameterBase`) | 集成体性・trivially copyable・16 バイトを失う。多相が要るのはコンポーネント側で、そこには基底がある |
| 登録簿の世代・解除・RAII / パラメータ ID / 正典名 | 使う場面が無い。identity は反射の型名とプロパティ名で足りる |
