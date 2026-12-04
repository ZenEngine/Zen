# Post Process Volume 設計案

作成: 2026-09-21。状態: **提案・未実装**。現行作業ツリーを読んだ上での設計。
同日改訂: プラグイン追加を初版からの前提とし、解決済み値は登録式の Settings オブジェクトとして保持する。
CPU 設定に POD 制約や一括 byte copy を要求しない。連続配置は必要になった場合の allocator 内部の選択とする。

**PostProcessVolume が PostProcessSettingsSet を直接所有し、再利用は既存の Prefab で行う。専用の PostProcessProfileAsset は導入しない。**
Volume は適用範囲、Resolver は View ごとの最終値、Renderer は描画を担当する。
組み込み効果とプラグイン効果は最初から同じ登録経路を使う。
描画設定の統一は §3-3 の入力契約を先に実装し、Volume の保存・Prefab 対応から独立して進める。

## 採用する構成

| 論点 | 採用案 |
|---|---|
| 設定内容 | Effect ごとの通常の型付き Settings と、上書き項目を示す OverrideMask |
| 公開編集 API | schema から生成する型付きの編集窓口。値・Override 状態・変更通知をまとめて扱う |
| 保存先 | Volume の Component データとして SettingsSet を保存 |
| 再利用 | Volume を含む Prefab。テンプレート更新・配置先の差分は既存 Prefab の責務 |
| 効果追加 | EffectTypeId、schema/codec、生成・コピー・補間・検証、renderer factory を登録 |
| 描画入力 | View ごとの合成済み Settings オブジェクトを所有する読み取り専用 Snapshot |
| 描画実装 | 登録された Renderer/既存 Pipeline node が Pass を所有。設定を明示引数で受ける |
| メモリ | 非 POD を許可。型付きの構築・コピー・破棄を使い、連続 byte 配列を API 契約にしない |

初版は Bloom / Exposure / DOF / Motion Blur と小さな外部 Effect を接続し、
Component 保存・Prefab・SceneSync・cook・資源参照を一組として完成させる。
ProfileAsset / ResPostProcessProfile / Inline-Profile 切替は作らない。

## 1. Unity PPv2 から取り入れるもの

### 設計の由来と採用範囲

PPv2 の `PostProcessVolume.cs` 冒頭には、Unity 5.6〜2017.1 当時の設計理由が明記されている。
独自 Effect の多相シリアライズを成立させるため Settings を ScriptableObject とし、
その Settings を Scene の Volume へ直接保持する方式は Prefab と相性が悪いため、
ディスク上の Profile asset に subasset として格納した、と説明されている。
同じ説明は ScriptableObject 化による Animator との非互換も認めている。
参照: [PostProcessVolume.cs の設計コメント](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/PostProcessVolume.cs#L5-L33)。

`ParameterOverride<T>` に対して FloatParameter 等の具体的な派生型を用意する形にも、
Unity の serialization 制限への対応という説明がある。
参照: [ParameterOverride.cs](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/ParameterOverride.cs)。

したがって、本案で採用するのは効果単位の拡張、項目 Override、Settings/Renderer 分離である。
「Effect 一件ごとに独立 asset object を作る」「設定を必ず外部 Profile に保存する」は必須原則にしない。
Zen では再利用・共有を既存 Prefab に任せ、Volume が SettingsSet を直接所有する。
Zen の Component schema / SceneSync / Prefab / cook を通す
SettingsSet の転送契約も初版に含める。C# asset serializer の多相対応だけで既存 Component が扱えるとはしない。

Profile asset が有用になるのは、Entity を生成せずに画作りの設定だけをカメラや複数の独立した
Prefab から参照・差し替えしたい場合である。その要件が具体化した時点で SettingsSet の asset 化を検討する。
現在の Volume 設定の再利用だけを理由に、二つ目の共有・編集・reload 経路を設けない。

### Unity と同じ制約を避けるための前提

**Prefab が既にあるだけでは、この設計が成立する保証にならない。現行 Zen のままでは未対応である。**
Unity PPv2 が直面した「異なる型の設定を保存し、Prefab と組み合わせる」という課題は Zen にもある。
Zen では Effect を独立した asset object への参照にせず、Component が所有する型付きの値として保存する。
値の保存形式は型 ID / version / fields / OverrideMask であり、実行時オブジェクトのポインタや配置を保存しない。
Texture 等だけを明示した asset 参照とし、所有する設定の複製と外部資源の共有を区別する。

この成立には Component の異種値 codec、Prefab の安定キーによる差分、clone/Undo、
依存資源の列挙、cook/SceneSync が一貫して同じデータを扱うことが必要である。
C# asset serializer の多相対応だけで保証したり、保存だけ通る PPV 専用 blob に閉じ込めたりしない。
非 POD の runtime Settings を許すことも、任意のオブジェクトを自動保存できるという意味ではない。
各 Effect の schema/codec で永続化する値と参照を明示する。

Authoring 実装の最初の到達点は、二種類の Effect を持つ Prefab の配置先で Bloom の一項目だけを変更し、
元 Prefab の Effect 追加・並べ替え・別項目の編集後も、その差分と未編集項目の伝播が維持されることとする。
保存・再読込・複製・Undo・cook・SceneSync を通して確認するまで、Prefab 対応済みとは扱わない。
個別パラメータの Sequencer 対応も別の binding 実装が必要で、inline 所有だけで解決したとはしない。

PPv2 の利点は、Profile を共有し、必要な Effect だけを追加し、個々の値を Override できる編集モデルにある。
Settings と Renderer が分かれ、独自 Effect も Volume の合成へ参加できる。
この構成は「洞窟では露出補正だけ変更する」「ダメージ演出だけ重ねる」という用途を表現しやすい。
これは設計上の評価であり、画質・速度の優劣を意味しない。
根拠: [PPv2 Quick start](https://docs.unity3d.com/Packages/com.unity.postprocessing@2.3/manual/Quick-start.html)、
[Custom effects](https://docs.unity3d.com/Packages/com.unity.postprocessing@2.3/manual/Writing-Custom-Effects.html)。

UE にも項目 Override、Priority、距離と Weight による Volume 合成がある。
独自 Post Process Material も挿入できるが、Material Instance のパラメータ合成は通常の PP 設定と異なり、未チェックの項目も親の値を使って合成される。
Zen では組み込みと独自 Effect に同じ Override 契約を与える。
根拠: [UE Post Process Effects](https://dev.epicgames.com/documentation/en-us/unreal-engine/post-process-effects-in-unreal-engine)、
[UE Post Process Materials](https://dev.epicgames.com/documentation/en-us/unreal-engine/post-process-materials-in-unreal-engine)。

採用するのは構造と操作性。Unity のクラス階層、Physics Collider 依存、具体的な距離減衰式まで互換にはしない。
PPv2 の参照実装にも型別補間と基底状態へのリセットがあるが、Zen の補間仕様は以下で独立して定義する。
参照: [PostProcessManager](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/PostProcessManager.cs)、
[ParameterOverride](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/ParameterOverride.cs)。

### 1-1. Unity / O3DE の実際の Settings 所有

2026-09-21 に確認した Unity PPv2 の `v2` ブランチでは、Profile は Settings オブジェクトの List、
カメラの PostProcessLayer は `Dictionary<Type, PostProcessBundle>` を持つ。
Bundle が合成先 Settings と対応 Renderer を結び、Renderer の `settings` は型付き参照となる。
Bloom には `TextureParameter dirtTexture` もあり、CPU 設定を POD 配列へ限定していない。
参照: [PostProcessLayer](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/PostProcessLayer.cs)、
[PostProcessBundle](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/PostProcessBundle.cs)、
[Bloom](https://github.com/Unity-Technologies/PostProcessing/blob/v2/PostProcessing/Runtime/Effects/Bloom.cs)。

O3DE の `development` ブランチでは、PostProcessSettings は各 subsettings を `AZStd::unique_ptr` で所有する
C++ オブジェクトである。PostProcessFeatureProcessor が View ごとの合成設定を管理する。
LookModificationSettings は LUT 合成用 vector と asset 参照を持ち、こちらも POD 限定ではない。
BloomParentPass は View をキーに `GetLevelSettingsFromView(view)`、さらに `GetBloomSettings()` で設定を取得する。
参照: [BloomParentPass](https://github.com/o3de/o3de/blob/development/Gems/Atom/Feature/Common/Code/Source/PostProcessing/BloomParentPass.cpp)。
ただし標準 PostProcessSettings の効果の種類は中央の一覧からマクロで列挙されるため、
この部分を「任意型を実行時登録する汎用ストア」とはみなさない。
参照: [PostProcessSettings](https://github.com/o3de/o3de/blob/development/Gems/Atom/Feature/Common/Code/Source/PostProcess/PostProcessSettings.h)、
[PostProcessFeatureProcessor](https://github.com/o3de/o3de/blob/development/Gems/Atom/Feature/Common/Code/Source/PostProcess/PostProcessFeatureProcessor.h)、
[LookModificationSettings](https://github.com/o3de/o3de/blob/development/Gems/Atom/Feature/Common/Code/Source/PostProcess/LookModification/LookModificationSettings.h)。

Zen は Settings と Renderer の対応付け、非 POD の設定型を許す点を採用し、
さらに任意の効果型を登録できる入口と、描画中に変更されない Snapshot の契約を設ける。

## 2. 現在の Zen と変更点

| 現状 | 設計への反映 |
|---|---|
| `Engine/Public/ZnEngine/Components/PostProcessVolume.h` は空の stub | SettingsSet と配置情報を持つ正式な Component にする |
| `RenderCore/Public/ZnRenderCore/RenderViewSettings.h` に Exposure / DOF / MotionBlur | 著者が書く値と、そのフレームの解決済み値を分ける |
| Bloom は `Renderer/Private/Post/BloomPass.h` のパス所有設定 | View ごとの設定を `AddPass` 引数で渡す形へ変更 |
| AutoExposure の大半はパス設定、補正値は `OutputNode::ResolveExposure` が CVar から取得 | 補正・測光・適応設定を解決済み入力へ集約 |
| `ViewportContext::CapturedView` を同期点で確定 | 同じ同期点で PP を解決し、描画中はそのコピーだけを読む |
| `ViewState` は View ごとに DOF 履歴・露出状態等を所有 | 履歴の所有者は維持。SettingsSet に履歴を入れない |
| Pipeline の Recipe / 宣言 / compile が既に存在 | PP 専用の別パイプライングラフを新設しない |

表のパスは `Engine/Sources/` からの相対パス。
`Docs/Design/RenderPipeline.md`、`RenderBinding.md`、`PostProcessDofMotionBlur.md` の契約を前提とする。

## 3. 責務とデータの流れ

```mermaid
flowchart LR
    P[Prefab の展開と差分適用] --> L[Volume 内の SettingsSet]
    L --> B[PostProcessVolumeBinder]
    V[Volume の形状と Weight] --> B
    B --> S[Scene の CPU Volume レコード]
    S --> R[View ごとの Resolver]
    D[Project defaults] --> R
    C[Camera / Runtime override] --> R
    R --> I[確定済み CapturedView]
    I --> G[既存 RenderPipeline / RenderGraph]
```

| 型・層（提案名） | 所有するもの |
|---|---|
| `PostProcessSettingsSet` | Effect の型付き値と OverrideMask の集合。独立 asset である必要はない |
| 既存 Prefab | Volume を含む Entity/Component の再利用、テンプレート継承、配置先の差分 |
| `PostProcessVolume` | SettingsSet、Global/Local、Shape、Weight、Priority、Layer、Enabled |
| `PostProcessVolumeBinder` | 既存の変更・可視性・Transform・asset reload 通知から CPU レコードを更新 |
| `PostProcessVolumeFeature` | RenderScene ごとの CPU レコード。GPU 資源・画面描画パスを持たない |
| `PostProcessResolver` | 候補選択、距離、順序、項目ごとの合成。World / RHI に依存しない純粋な処理 |
| `PostProcessSnapshot` | View の合成済み Settings オブジェクトを所有する不変の集合。authoring の Override checkbox は持たない |
| `PostProcessRegistry`(旧提案名 `PostProcessEffectRegistry`) | 安定した型 ID、schema、既定値、中立値、補間・検証規則。詳細 = `PostProcessRegistry.md` |
| `PostProcessTypeTable` | 登録世代ごとに確定する EffectTypeId → slot / 型情報 / 生成・コピー・補間操作 |
| Renderer 側 adapter | 解決済み型と Pipeline node/pass の対応。GPU 資源・入力・履歴の契約 |

Binder は既存 `ComponentRenderBinderRegistry` へ登録する。
別の WorldObserver から変更を拾う経路は作らない。既存 Binder が消費する変更集合と競合し、
階層可視性や hot reload の規則も二重化するため。
Volume は画面外でもカメラに影響するため、描画 frustum では候補を捨てない。

Engine は Component / Resource、RenderCore は公開する解決済み値と補間記述、Renderer は CPU レコードと描画、
RenderIntegration はその結線を担当する。Renderer から Entity や editor asset を参照しない。
登録情報の source schema と runtime descriptor は安定した EffectTypeId と schema version で照合する。
Feature は Engine の Component / Prefab / `TResourcePtr` を直接保持しない。
RenderIntegration が Component 設定から RenderCore 定義の不変 SettingsSet 表現を作り、
参照資源の型消去した寿命 pin（`SettingsDataLease` 相当）と共に CPU レコードへ渡す。
Prefab の継承・差分適用はその前に完了させ、Resolver と Renderer に持ち込まない。
解決済み snapshot は初版から登録式ストアとし、Bloom/DOF 等もプラグインと同じ経路で登録する。
全 Effect を列挙した集約 struct / enum / switch は設けない。Texture は結線層で寿命管理された描画用参照へ変換する。

### 3-1. プラグインからの登録と型付き取得

効果ごとの `BloomParams` / `PosterizeSettings` は具体的な C++ 型として定義する。
可変にするのはそれらを収容する集合であり、個々の値を文字列キーと任意型へ分解する必要はない。
プラグインは authoring/cook schema、CPU 側 Effect descriptor、Renderer 側 adapter/node を登録する。
CPU descriptor は生成・型に応じたコピー/clone・破棄・既定値へのリセット、Override を使う補間、
検証、中立値/IsActive の操作を持つ。非 POD の Settings も普通のコンストラクタとデストラクタで管理する。
共通 float/color 等の補間は reflection metadata から生成する。
フィールド名・型・アクセス方法を PP 専用の `.Field(...)` API で再定義する方式は採用しない。

#### リフレクションを設定定義の正本にする

Settings の `ZNSTRUCT / ZNPROPERTY` を正本とし、既存 TypeInfo からフィールド列、型、
offset、alias、配列・資源参照操作を得る。PP 用の Blend / Scope と数値範囲を属性として追加し、
HeaderTool の生成情報を native descriptor と editor/cook schema の両方へ伝える。
属性の格納基盤は Core の反射機構、PP の意味の解釈は RenderCore として層の依存を維持する。

構文案（PPBlend / PPScope / ClampMin / ClampMax は現行 native HeaderTool に未実装）:

```cpp
ZNSTRUCT()
struct BloomParams
{
    ZEN_REFLECT_BODY_VALUE()

    ZNPROPERTY(PPBlend = Linear, ClampMin = 0, ClampMax = 1)
    float strength{ 0.0f };

    ZNPROPERTY(PPBlend = Linear, ClampMin = 0, ClampMax = 1)
    float radius{ 0.85f };

    ZNPROPERTY(PPScope = PolicyOnly)
    uint32_t maxMipCount{ 6 };

    ZNPROPERTY(PPScope = PolicyOnly)
    bool karisAverage{ true };
};

// 登録口の提案。フィールドは再列挙しない。PPScope 省略時は Look。
effects.RegisterReflected<BloomParams>("Zen.Bloom", /* schemaVersion */ 1);
```

効果の安定 ID / version、特殊な補間・検証・Finalize、Renderer との対応は登録側に残す。
型だけから演出上の意味は推論しない。例えば同じ float でも強度の線形補間と
焦点距離の逆数空間での補間は異なり、文字列・参照・Curve・配列も意味を明示する必要がある。
一般的な型の既定ルールを用意し、例外だけ属性・専用 callback で指定できるようにする。
登録時に reflection を補間・検証用の確定済み descriptor へ変換し、フレーム中は
文字列属性の解析や schema の再構築を行わない。値へのコピーは型付き操作を使う。

現行基盤への追加は次に限定する。

- HeaderParser / CodeGenerator / TypeInfo / schema 出力・読込へ属性を伝える。C# 側の Property.Meta が
  存在するだけでは native 側からこの情報が届く保証にならない。
- PP field の識別は名前(改名は `Alias=`)。明示の永続番号 `ZNPROPERTY(Field=N)` は廃止済み(#124)なので、
  native と editor の PP field 記述も名前で結ぶ(`ReflectedField.fieldId` は名前のハッシュで、実行時の内部キー)。
- TypeInfo の既存の構築・破棄に加え、登録テンプレートで T のコピー操作を生成する。
  非 POD の設定を offset/size だけで byte copy しない。

これは個々の Settings 型の定義を一元化する変更であり、§4 の異種 SettingsSet の保存・Prefab 差分・
SceneSync 対応が自動的に完成することを意味しない。

#### ゼロからの長期保守でも通常の値と OverrideMask を選ぶ理由

既存コードの移行コストを除いても、通常の Settings + 別 OverrideMask を内部表現として採用する。
理由は計測していない性能差ではなく、描画の値、PP 合成、Prefab 差分、アニメーション、保存形式を
それぞれ独立して変更できるようにするためである。値＋Override 状態を持つ `Parameter<T>` でも
同じ責務分離は実現できるが、エンジン共通の反射やツールの値型へ PP の編集状態を含める必然性はない。

ただし値と Mask を呼出側に別々に操作させる設計は採用しない。公開 API は生成した編集窓口にする。

```cpp
// 構文案。戻り値は保存オブジェクトではなく、所有元とフィールドを指定する一時的な編集窓口。
auto bloom = project.postProcess.Edit<BloomParams>();
bloom.strength.Override(0.04f);
bloom.strength.ClearOverride(); // 値を残して合成への参加だけを解除
```

編集窓口は scope/値を検証し、値と Mask を整合して更新して所有元へ変更を通知する。
Editor の Undo/Prefab 差分は同じ変更操作を編集 session が記録する。runtime の呼出しに Undo を強制しない。
読み取りには const 値を公開し、編集窓口から生の mutable Settings や独立した Mask の書込み口を公開しない。
メンバポインタを取る `Override<T>(&T::field, value)` は補助 API として残せるが、標準的な利用コードに要求しない。

保存上の identity は安定した EffectTypeId / Field ID とし、値と Override 状態をその ID に対応させる。
内部 Mask の slot/bit 番号や C++ の member offset を保存契約にしない。改名・型変更の移行と
未知 Plugin データの保全（対応前は保存拒否）は、どちらの内部表現を選んでも必要な契約である。
汎用反射と編集操作の基盤を整備せずに Mask 分離だけを導入するなら、この案の保守上の利点は成立しない。

```text
Plugin の Effect 登録
  → 不変 PostProcessTypeTable を作成（登録世代単位）
  → View ごとの builder が既定値を初期化し、Volume を合成
  → Freeze → PostProcessSnapshot
  → CapturedView → RenderView → TryGet<T>() → Pass 引数
```

登録と読取りの API 概念（未実装）:

```cpp
// Plugin: field 定義は reflection から生成し、stable ID / version を対応付ける
effects.RegisterReflected<PosterizeSettings>("Example.Posterize", 1);
// GPU node の登録・Recipe への配置は既存 Pipeline 機構で行う

// Plugin renderer: 型付きの読み取り専用値を取得
if (const auto* settings = ctx.view.PostProcess().TryGet<PosterizeSettings>())
{
    // snapshot の実効 gate と IsActive を確認してから Pass を積む
    color = pass.AddPass(ctx.graph, color, ctx.view, *settings);
}
```

- 保存上の識別子は namespace を含む安定した EffectTypeId。内部 slot は登録世代内だけの高速な添字で、
  asset へ保存しない。重複 ID は明示的な更新手続きを除き登録エラーにする。
- Source/cooked schema version と native の型/ABI version は別に管理する。
  `TryGet<T>` は ID に加え、登録した T の型契約と世代を確認する。size/align が一致するだけでは同じ型とは見なさない。
  DLL 境界の `typeid` や静的変数のアドレスを永続 ID にしない。
- TypeTable は登録時に slot を確定する。Snapshot は slot ごとの型消去した owning handle の配列を持ち、
  実体は型付き Settings オブジェクトとして生成する。共通基底＋virtual destructor、または登録 deleter で破棄する。
  配列の要素（handle）が連続でも、Settings 本体まで連続である必要はない。
- `String`、可変長配列、Curve、Texture/Material 等の所有参照も、コピー・補間・寿命の契約を持てば許可する。
  文字列や asset 参照の補間は離散選択、Curve/LUT は専用規則など、型ごとの意味を宣言する。
  非 POD オブジェクトを `memcpy` しない。CPU 設定と cooked product の wire 表現、GPU 定数は別の形式とする。
- Builder は登録型の Settings を生成または再利用し、毎回既定値へ戻して合成する。Freeze 後に mutable pointer は公開しない。
  登録済みの型は入力 SettingsSet に存在しなくても解決済み既定値を持つ。型の不在、型不整合、効果の中立状態を区別する。
- Snapshot は TypeTable と Settings 群の寿命を所有する handle。CapturedView / RenderView に handle を渡し、
  次フレームの builder は使用中の Settings を書き換えない。ポインタ配列だけをコピーして可変な実体を共有してはいけない。
  参照先の Curve 等も不変世代を保持するか、必要に応じて clone し、`const` pointer だけで不変性を保証した扱いにしない。
- Settings は View ごとの frame storage/pool に再利用できる。可変長データも capacity の再利用や不変データ共有を使う。
  初版から一律の連続配置を要求せず、確保や走査の実測に応じて最適化する。
- Node は TypeTable に解決した slot をキャッシュできるが、そのキャッシュには登録世代を含める。
  TypeTable と Pipeline plan の対応を発行時に検証する。Plugin 更新は新しい組を検証後に公開し、古い組は
  snapshot / node / callback の利用終了まで保持する。コードを参照中の DLL は unload できない。

`PostProcessSnapshot` は外部から与える View 入力として RenderCore に置く。
既存 Pipeline ProductStore の型付き slot という実装方針は参考にするが、ノード間成果の mutable store と所有権を共有しない。
ProductStore の trivially-copyable 制約も引き継がない。
描画パスは取得した T を `const&` で受け、RenderGraph の遅延実行へ必要な値をコピーするか、実行終了まで不変 Settings を所有する。
GPU へは各 Pass が生成済み定数型に変換する。CPU オブジェクトの配置を GPU の定数配置と同一視しない。

#### 型から設定インスタンスを高速に取得する

描画の頻出経路は **TypeTable 確定時の slot 割当 + Node/Plan 準備時の型付き Handle 解決**とする。
Registry は型情報を管理し、インスタンスは各 View の Snapshot が所有する。
登録中の可変 Registry から slot を借りず、公開済み不変 TypeTable に対して Handle を発行する。

```cpp
// Node/Plan の準備時。安定 ID の検索と T の型/ABI 契約の照合を一度行う。
_bloomHandle = types.ResolveHandle<BloomParams>();

// View を描くたびに、その Snapshot の値を取得する。
const BloomParams& bloom = ctx.view.PostProcess().Get(_bloomHandle);
```

Handle は型付きの `EffectHandle<T>` とし、内部に slot と TypeTable の同一性を持つ。
slot や型を利用側が勝手に組み合わせて構築できる API にはしない。
TypeTable の識別は登録元と世代を区別できるものにする。単独の世代番号だけでは複数 Registry を区別できない。
Plan / Snapshot が TypeTable の寿命を保持する場合は、その table オブジェクトの同一性でもよい。

Snapshot は同じ slot 順の参照表を持つ。取得の中心は `entries[slot].settings` の読み取りと
検証済み T への cast であり、文字列・RTTI・hash table を毎回検索しない。
Settings 実体は適切に構築された型付きオブジェクトで、参照表を連続配置しても実体に POD 制約は生じない。
設定の所有・破棄情報は Snapshot が別途保持し、参照表だけをコピーして可変オブジェクトを共有しない。

- `TryGet(handle)` は table 不一致・範囲外・不在を検証し、失敗なら null を返す。
  必須 `Get(handle)` は契約違反を報告し、不正な cast を実行しない。
- Render 入口で Plan と Snapshot の TypeTable 一致を必ず確認する経路では、検証済み accessor を渡し、
  取得ごとの table 検証を省ける。入口検証のない呼出側に unchecked API を公開しない。
- 必須型の欠落は Plan 構築時のエラー、任意型は未登録として扱う。
  strength=0 や Gate による実行抑制でも、登録済み型の既定インスタンスは存在する。
- cache するのは Handle であり Settings のアドレスではない。アドレスは View / frame ごとに変わる。
  生参照を使う間は対象 Snapshot の寿命を保持する。
- `Get<T>()` / `TryGet<T>()` は編集・診断向けの便利 API として残せる。
  template-local static に最初の Registry の slot を永続 cache する実装にはしない。
- Plugin 更新では新しい TypeTable と Plan の組へ切り替える。旧組を使用中の Snapshot/Node と
  型操作 callback / DLL の寿命は維持し、古い slot を新しい table へ流用しない。

既存 ProductStore は `IndexOf` 内で hash table を検索する実装なので、現在の型付き `Read<Tag>()` が
既に検索を省いているとは扱わない。PP の Handle 取得はこの型付き API の利便性を保ちつつ検索を準備時へ移す。
本体の連続配置・allocator・アクセス表の分離は、実測で必要なら追加する。最初から raw byte arena を要件にしない。

### 3-2. 設定・描画 Pass・資源の所有

設定にファイルパス等の String や asset 参照を持たせることは可能。ただし描画時にパス検索や同期 load はせず、
結線時に ready な描画用資源を解決し、その世代を使用終了まで保持する。
描画 Pass オブジェクトへの参照も技術的には保持できるが、可変な Pass を Volume の補間対象にはしない。
Effect の登録情報が Settings の型と renderer/node factory を対応付け、Pipeline/renderer が Pass/PSO を所有する。
View ごとの履歴は既存 ViewState 側に保持する。必要な Pass/サービス間連携は型付き context/capability で渡す。
設定と renderer を一組として参照できる構造は許すが、SettingsSet の clone が Pass/PSO まで複製する意味にはしない。

連続領域への配置自体は POD を要求しない。非 POD を配置するなら正しい構築・コピー/移動・破棄と alignment を管理する。
一方、前案の「任意設定を raw byte copy できる」制約は本設計から撤回する。

### 3-3. 現在分散している描画設定を統一する

**全 PP の描画時の設定元を `RenderView::PostProcess()` 一つにする。**
入力元が Volume、View の明示設定、Project defaults、品質設定、開発用 CVar のどれであっても、
同期点で同じ登録式 Snapshot に確定する。Pass 内に別の設定の正本を残さない。
AA/upscaler の選択、解像度、照明等の全 Renderer 設定をこの変更で PP に移すものではない。

| データ | 所有者・扱い |
|---|---|
| 編集する PP の値 | Volume / Camera / Project / View base が `PostProcessSettingsSet` を所有。値と明示した OverrideMask |
| フレームで共通の品質・開発用操作 | 全 View の入力確定前に一度取得。View ごとの解決には同じ不変データを渡す |
| 描画する PP の値 | `PostProcessSnapshot`。登録された型ごとの最終値と小さな実行制限 metadata |
| ViewMode / ShowFlags / editor 表示 | `RenderViewSettings` に残す。ShowFlags は PP の実行制限を確定する入力にも使う |
| 時間的な履歴・適応済み露出 | `ViewState`。設定 Snapshot に入れない |
| PSO / shader / ACES の不変表 | Pass / Pipeline。設定を変えても再生成を要求しない |

`RenderViewSettings.exposure / depthOfField / motionBlur` は全呼出側の移行後に削除する。
ViewportContext は PP の編集元を `PostProcessBase()` として別途所有し、描画結果を書き戻さない。
PPV 未導入でも Project defaults + View base + 品質・開発操作だけで Snapshot を作れる。

公開 API の概念（未実装。細部の allocator / smart pointer は既存基盤へ合わせる）:

```cpp
// 書き手。Override() は値と「明示して設定した項目」を一緒に更新する。
PostProcessSettingsSet& ViewportContext::PostProcessBase();

// CapturedView と RenderView は同じ不変データを所有する handle を保持する。
struct CapturedView {
    CameraState camera;
    RenderScene* scene;
    RenderViewSettings settings;       // PP の値はここから除く
    PostProcessSnapshot postProcess;
    // frame / time 等の既存メンバーは省略
};

void RenderView::SetPostProcess(PostProcessSnapshot snapshot);
const PostProcessSnapshot& RenderView::PostProcess() const;

// PostProcessSnapshot の読み取り API
template<class T> const T* TryGet() const;
template<class T> const T& Get() const;  // 登録が必須の型。未登録/不整合は契約違反
template<class T> EffectExecutionGate Gate() const;

// Resolver は World / Component / CVar を読まない。
// inputs = 同期点で取得した view 情報、基底、Volume レコード、override、実行制限。
PostProcessSnapshot Resolve(
    const PostProcessTypeTable& types,
    const PostProcessResolveInputs& inputs,
    PostProcessBuilder& scratch);
```

Resolver の処理自体は共有し、builder / 解決結果は View ごとに独立させる。
毎回登録既定値から始めて §6 の順序で合成する。Volume がゼロでも登録型の最終値は存在する。
`TryGet<T>() == nullptr` は型の不在/不整合を表し、amount=0 や表示 OFF を表すものではない。
新しい Plugin の既定値は原則として中立値とし、登録だけで画像を変えない。
既存 Bloom の強度 0.04 等は Project defaults で明示し、移行時の見た目を維持する。

#### 最終値は一か所、設定できる入力元は項目ごとに定義する

解決済みの `T` は画作りの値と品質等の実効値を共に持ってよい。
例えば `BloomParams` は strength/radius と maxMipCount/karisAverage を持つが、
後者を Volume で編集・補間できることにはしない。別の QualityStore は作らない。
登録 descriptor に field scope を持たせ、Volume/Camera/runtime layer が書ける項目と、
Project/View の描画方針や開発用操作だけが書ける `PolicyOnly` 項目を区別する。
Policy の捕捉値にも登録型のコンテナを使い、Effect 追加のたびに中央の固定 aggregate を増やさない。

scope は UI だけでなく schema/codec/cook と OverrideMask の検証にも適用する。
合成は常に許可された項目だけを更新する。最初の Volume の `T` を丸ごと代入して
非 Override 項目や PolicyOnly 項目まで混ぜる実装は認めない。
品質上限、対応能力、表示抑制を登録操作で最終化した後に Freeze する。
ShowFlags や既知の非対応 projection 等は Gate に理由付きで保持する。
Graph 入力の欠落など描画時に初めて分かる失敗は adapter が診断し、Snapshot を変更しない。

| 型 | Volume 等で設定する値 | PolicyOnly / 別の責務 |
|---|---|---|
| `BloomParams` | strength、radius、将来の dirtTexture / dirtIntensity | maxMipCount、karisAverage |
| `ExposureParams` | Auto/Manual、manualEV100、補正 EV、適応速度、測光 percentile、露出 EV 範囲 | 測光レンジ、校正値 middleGray、自動適応の許可、開発用操作 |
| `DepthOfFieldParams` | amount、focusDistance、fStop、bladeCount/rotation、口径食、scatterThreshold | Camera/View の光学入力、計算半径上限、temporalBlend、scatter/temporal の許可、debug 表示 |
| `MotionBlurParams` | shutterFraction | sampleCount、実装上の半径上限、debug 表示 |
| `TonemapParams` | 初版は Volume 対象なし | Project/View の出力演算子、表示出力の契約。独立した露出値を持たない |

測光レンジは現在の固定プリ露出と FP16 保存範囲に制約があるので、普通の演出用パラメータとして公開しない。
光学値は現状の Camera の不足を踏まえ §7 の View 基底値を使い、将来の物理 Camera と二重管理しない。

#### Pass は明示した最終値を受け取る

```cpp
const auto& pp = ctx.view.PostProcess();
const auto& bloom = pp.Get<BloomParams>();
if (pp.Gate<BloomParams>().allowed && bloom.strength > 0.0f) {
    color = bloomPass.AddPass(ctx.graph, color, ctx.view, bloom);
}

// GPU 自動露出の結果と手動露出は、同じ ExposureParams から選択する。
const auto& exposure = pp.Get<ExposureParams>();
ExposureInput exposureInput = BuildExposureInput(
    ctx, meteringColor, exposure, ctx.state.autoExposure);
color = tonemapPass.AddPass(ctx.graph, color, outputExtent,
    exposureInput, pp.Get<TonemapParams>());
```

`ExposureParams` に現 `AutoExposureParams` の指示値を統合する。
**(2026-09-22 実施)**: `AutoExposureParams` / `TonemapParams` は廃止し `ExposureParams` 1 つ(mode / manualEV100 / compensationEV(両モードで常に効く)/
min・maxEv100 / speed / percentile / 計測レンジ)。`TonemapPass::AddPass` は解決済みの線形露出(`ExposureProduct.manualExposure`)を引数で受け、
上の疑似コードの `pp.Get<TonemapParams>()` は無い。`r.AutoExposure 0` は「線形倍率 1」ではなく **Manual への強制**(manualEV100 が効く)に変えた。
実体は PostProcessRegistry.md §6。
`ExposureInput` は固定の線形倍率または Graph 内の GPU 露出バッファを示す描画時の結果であり、
保存対象の設定でも Snapshot のメンバーでもない。現在の `ResolveExposure` は
`BuildExposureInput` 相当の名前にし、Volume の CPU 合成と役割を区別する。
一つの View 描画で露出適応を二重実行しない。Main / debug の各経路は必要な一回を実行し、
同じ Graph 内で複数の消費先がある場合は結果を共有する。
適応(明順応・暗順応)の経過時間は `AutoExposurePass::AddPasses` に渡す時刻の差。描画では `ExposureNode` が**実時間**
(`PlatformInstant`)を渡す = 一時停止中も撮影の待ち合わせ中も適応は進む(PlayPause.md §3.3「自動露出(実時間)」と一致)。
1 フレームの進み幅は 0.1 秒で頭打ち、時刻の巻き戻りは 0 秒(次に進んだぶんから再開)。追従は指数(`1 − exp(−速さ·dt)`)で
フレームレートに依らない(RendererTests `AutoExposureTest` の時間適応 4 本がテストから時刻を渡して解析解と照合)。
既知の限界: 実時間なので固定刻みの撮影(`app.FixedDeltaSeconds`)でも撮影時の露出は実行ごとに少し違いうる(2026-10-04 時点・未対策)。
露出から求める固定倍率を `TonemapPass::Settings().exposure` の別設定として保持しない。
Manual 時は既存の物理 EV100 変換を維持し、middleGray は Auto と同じ確定済み校正値を使う。
補正 EV は初版では Auto の指示値として扱う。

Bloom / AutoExposure / Tonemap の可変 `Settings()` と `_settings`、設定省略 overload は移行後に削除する。
DOF/MB の明示 `const Settings&` 引数は活かし、quality/debug も同じ確定入力から受け取る。
Node/Pass は CVar や編集元を再読せず、GPU 定数化と Graph 構築を行う。
遅延 callback は必要値をコピーするか Snapshot の寿命を保持し、stack の設定参照を捕捉しない。
AutoExposure の histogram は作業領域であり設定でも履歴でもない。現在の Pass 所有を維持する場合は
同時利用を直列化する契約を守り、並列 View で Pass を共有する場合は frame/view の作業領域へ移す。

#### CVar の互換入力も同期点へ寄せる

全 viewport の Capture ループの前に、登録された `CaptureControls` 相当の操作で
この範囲の CVar を一度取得する。各 Effect の `Finalize` は捕捉値を受け取るだけとする。
Console からの変更を同期点へ確定させ、同じフレームの View が途中の変更を別々に読むことを避ける。
View 固有の ShowFlags / 出力方針はその View の入力から適用する。

- `r.Bloom=1` は実行許可。strength=0 を強制的に有効化しない。
- `r.DOF=2` / `r.MotionBlur=2` のときだけ、対応する強制パラメータを適用する。ShowFlags は越えない。
- `r.AutoExposure=0` は Auto の適応を止め、既存互換の線形倍率 1 を選ぶ。Manual の EV100 は有効のまま。
- `r.AutoExposure.Compensation` は Auto の合成済み補正へ加える開発用 EV 差分とする。
  既定 0 を常時絶対値 override にして Volume の補正を消さない。Project の画作りは SettingsSet に移す。
- `r.Tonemap` は `0=Project/View に従う、1=GT 強制、2=ACES2 強制` とし、既定を 0 にする。
  Project の既定は ACES2 のまま。既定値と明示的な強制を区別し、1/2 の操作は引き続き使える。
  **実装済み(2026-12-03)**: 演算子は `TonemapParams`(Effect = `TonemapEffect`)が持ち、`r.Tonemap` は 0 = 設定に従う / 1 = GT / 2 = ACES 2.0 / 3 = UCS の強制(HdrOutput.md §4)。
- DOF/MB の debug 表示・temporal/scatter の抑制も確定入力に含める。Snapshot に抑制理由を残す。

RenderIntegration が camera/scene/view base/表示方針を一度取得し、その同じ入力で Resolve してから
CapturedView を公開する。Capture 後の camera を再読する、または描画時に CVar を適用し直す経路は設けない。
Preview / thumbnail の固定露出の書き手、DebugSpheres / DebugView の読み手、直接 RenderView を作るテストも移す。
PP を使う pipeline は対応する登録世代の Snapshot を必須とし、ミニ View には既定値の Snapshot を明示して渡す。
PP を使わない pipeline に無用な解決を要求しない。

## 4. SettingsSet と保存・編集モデル

論理データモデル（保存形式と runtime class の配置が同一である必要はない）:

```text
PostProcessSettingsSet
  effects[]
    typeId        : 安定した EffectTypeId
    active        : この block が合成に参加するか
    values        : 効果ごとの型付き設定（非 POD も可）
    overrideMask  : 上書きする項目の安定した Field ID 集合

PostProcessVolume
  settings : PostProcessSettingsSet
```

新規 Volume は空の SettingsSet で始め、その場で Effect を追加できる。
再利用したい Volume は通常の Entity と同じ操作で Prefab 化する。
配置先では位置・形状・Weight・個別の設定を差分として編集し、未変更項目はテンプレートの更新を受け取る。
コピーは block/container の deep copy とし、参照する asset の identity は共有する。
Prefab 化・Unpack・差分の Apply/Revert・Undo は既存の編集操作へ統合する。

概念例（完成済み API ではない）:

```text
CaveVolume.prefab / PostProcessVolume.settings
  Exposure
    [x] CompensationEV = -0.7
    [ ] SpeedUp        = 3.0
  Bloom
    [x] Strength       = 0.02
    [ ] Radius         = 0.85
```

- SettingsSet に存在しない Effect と、Override が OFF の項目は下位設定をそのまま継承する。
- OFF の値も Component の保存データに残す。チェックを戻した際に編集内容を失わない。
- 同一 SettingsSet 内の同一 EffectTypeId は一件。表示順は整理用であり GPU 実行順ではない。
- Block の `Active=false` はその Block の寄与を止める。下位で有効な Effect まで無効にはしない。
- 下位の Effect を消す操作は、その Effect の中立値を Override する専用操作として提供する（§6）。
- 保存データの継承は Prefab に任せる。描画時には複数 Volume の疎な合成を行う。

**Prefab の差分と PPV の OverrideMask は別の状態である。** 前者はテンプレートからの継承、
後者は描画時に下位の Volume/既定値を上書きするかを表す。
たとえば Prefab から継承した `Bloom.Strength=0.2, Override=true` は、配置先の Prefab 差分が無くても描画に寄与する。
値と OverrideMask の各フラグをそれぞれ Prefab の差分として編集・Revert できるようにする。

Source の Effect 群は C# の `List<PostProcessEffectBlock>` と `[ZnClass("Zen.PostProcess.Bloom")]` 等の派生型で表現できる。
値は通常の反射フィールド、Override 状態は block の mask として保存する。FloatParameter 等の項目ごとの class 階層を必須にしない。
mask の Field ID は登録 schema の安定キーへ対応付け、名前変更時は値と mask を共に移行する。
描画側に渡す Settings は同じ論理フィールドの解決済み値のみで、mask は含めない。

既存 `FieldTaggedSerializer` は多相リストに対応するが、Component の `StructValueTaggedCodec` は
固定の StructId を前提とする。SettingsSet 専用の異種 Effect list 表現/codec を追加し、登録 descriptor の
型 ID・schema version・フィールド payload・OverrideMask を通す。
保存、Prefab、cook、SceneSync の各経路でこの同じ論理契約を使い、C++ の任意のメモリ配置を wire として送らない。
Effect を一種類増やすたびに Component codec へ case を追加する方式にはしない。
個別項目の変更は親 Volume の dirty/MarkChanged へ伝え、Effect 内の LUT 等の asset 参照も再帰的に列挙する。
現行 SceneSync の top-level asset 参照走査だけでは足りないため、これも初版の結線作業に含める。
Prefab/Undo の対象は `(EffectTypeId, stable Field ID)` で識別し、リストの添字には依存させない。
現行 Prefab の FieldPath は配列の添字を使い、長さ変更では配列全体を差分にするため、そのままでは足りない。
EffectTypeId をキーとする差分比較・適用・追加削除の契約を初版に含め、Effect の追加・並べ替え後も
無関係な項目の継承と既存の配置先差分を維持する。

Cook は `ZNSTRUCT(Product)` / ZPRB に従う型付き payload と Effect の索引を出力する。
runtime の型 ID は明示固定し、フィールドは名前で識別する(`Field=N` は廃止済み。#124)。メモリアドレス・配列順・C# クラス名由来の不安定 ID を保存しない。
Source は既存の名前キーを維持し、rename は `ZnPropertyAlias` / `ZnClassAlias`、型変更は
明示 version と deserialize migration、cooked layout 変更は recook で扱う。
設定は Level/Prefab の Component payload として cook し、専用 Profile resource は新設しない。
補間用の型記述・索引は cook/load 時に準備し、フレームごとの反射走査とヒープ確保を避ける。

LUT 等の参照資源は source 側でも型付き asset ID を使う。
参照を任意 blob に隠さず、ImportMap / 依存 cook / resource 世代の追跡を通す。

共有する設定の変更は Prefab の編集、Volume 単位の調整は配置先の Prefab 差分として扱う。
再利用する別のテンプレートが必要なら既存の Prefab 複製・ネストの仕組みを使う。
Runtime の一時変更は View 宛ての独立した Override layer に保持する。共有 asset は書き換えない。

現行 serializer は未知の `$type` を拒否し、未知フィールドを保持しない。
初版から登録された Plugin Effect を扱い、未知 schema を検出した SettingsSet は保存を止める。
そのため SettingsSet の strict deserialize、または load ごとの欠落診断を所有する Asset/Level の保存禁止状態へ伝える
経路を追加する。既存のプロセス全体で重複排除される警告ログだけを保存判定には使わない。
Plugin が欠けた状態でも編集・保存できる運用を提供する前に、不明 Block / 不明フィールドの raw データを
無損失で保持する保存契約を追加する。初版は明示的な読込/保存エラーで欠落を防ぐ。
Cook は未知 Effect を黙って落とさずエラーにする。

## 5. Volume と View の選択

```text
PostProcessVolume
  Enabled = true
  Settings : PostProcessSettingsSet
  Mode = Global | Local
  Shape = Sphere | OrientedBox
  Radius = 1 m                 // Sphere、local 寸法
  HalfExtents = (1, 1, 1) m    // Box、local 寸法
  BlendDistance = 2 m
  Weight = 1
  Priority = 0
  TieOrder = 0
  LayerBits
```

Shape は sibling Transform を使う軽量な幾何情報。Physics の有効化・衝突フィルタ・更新周期には依存しない。
Radius / HalfExtents は正の値とし、Shape の中心・回転は Transform、寸法にはその scale を適用する。
初版は Sphere / OBB。Sphere は uniform scale、OBB は直交軸と各軸寸法を許可する。
非一様 Sphere scale と shear は editor/cook で検出し、黙って別形状に変換しない。
`BlendDistance` は変換後の形状表面から測る **world 単位の外側距離**。

View 側は `volumeMask` と `VolumeEvaluationMode = Scene | ExplicitOnly`、任意の Trigger を持つ。
Trigger 未指定時はカメラ位置。明示的な参照が失われた場合もカメラへ戻し、診断に表示する。
カメラ自体が無い View には Local を適用せず、Global と明示 SettingsSet のみ評価する。
Trigger は適用範囲の判定だけに用い、DOF の視点や投影行列は変更しない。
Camera の SettingsSet・Weight・Mask 等は小さな `CameraPostProcessComponent` に分ける案とする。
Camera 側も再利用は Camera を含む Prefab で行い、独立 Profile 参照を要求しない。

対象 Scene と mask が合う候補に対して、内部なら `d=0`、外部なら表面への最短距離を求める。

```text
Global: spatial = 1
Local, B > 0: t = clamp(1 - d / B, 0, 1)
              spatial = t*t*(3 - 2*t)      // smoothstep
Local, B = 0: spatial = inside ? 1 : 0
alpha = clamp(Weight, 0, 1) * spatial
```

境界を inside に含める。B は 0 以上、NaN/Inf は不正入力として拒否する。
初版は距離カーブを一種類に固定し、互換性が必要になるまで Curve asset は導入しない。
空間検索は Global リスト + BlendDistance 分だけ拡張した Local AABB の候補検索。
最初は線形走査と更新時 sort で十分か計測し、Volume 数が増えたときに同じ契約で spatial index を入れる。

## 6. 合成規則と有効・無効

毎 View・毎フレーム、既定値から作り直す。前フレームの合成結果からは始めない。

```text
Engine defaults
  → Project default SettingsSet（プロジェクト設定内）
  → View base override（viewport の明示した基底値）
  → Scene volumes（Global / Local を同じ列で sort）
  → Camera override SettingsSet
  → Runtime override layers（damage / cutscene 等）
  → Editor の明示的な表示 override
  → Development 用の強制値
  → Quality / ShowFlags / 対応能力による最終実行制限
```

Scene は `(Priority, TieOrder, PersistentInstanceId)` の昇順で適用する。大きい値が後。
同 Priority が重なる場合は UI で知らせ、TieOrder を設定可能にする。
PersistentInstanceId は配置インスタンスの安定 ID。runtime spawn は World 内の明示した採番順を使い、
pointer 値や読み込み完了順には依存しない。再現に必要な spawn 順は replay 側が記録する。
Global が常に先という特別規則は設けない。背景用 Global は低 Priority に置く。
Camera/Runtime は上位チャンネルなので、Scene の巨大な Priority で越えない。

既存 `RenderViewSettings` の PP 設定を書いている呼出側は、明示フィールドを持つ View base override へ移す。
単なる struct の既定構築は Override を作らず、現在値と既定値の一致比較から編集意図を推測しない。
legacy の明示設定を取り込む adapter は DOF.enabled を amount=0/1、MB.enabled=false を実効 shutter=0 に写す。
元の編集値は保持する。プレビューの固定露出など、Scene に上書きされたくない指定は
ExplicitOnly または末段の明示的な表示 override とし、基底値との優先関係を隠さない。

連続パラメータは Override された項目だけを `current = lerp(current, target, alpha)` で更新する。
これは優先順の逐次補間であり、Volume 全体の重みを正規化した平均ではない。
例: 基底 0 → A:値1・alpha0.5 → B:値0・alpha0.5 の最終値は **0.25**。
高 Priority でも alpha=0.2 なら下位の寄与を残す。

| 項目 | 初版の規則 |
|---|---|
| 通常 float/vector | 指定された単位で lerp |
| Color | linear RGB で補間。sRGB 入力は先に変換 |
| Exposure compensation / manual exposure | EV / EV100 のまま lerp。プリ露出の変換は Renderer 境界だけ |
| Focus distance | descriptor で正の距離を検証し、diopter（1/m）で補間 |
| bool / enum | alpha >= 0.5 で target を採用。段差があることを UI に明示 |
| 資源参照 | pointer/GUID は補間しない。初版で必要なら上記と同じ離散選択 |
| LUT（将来） | 専用 adapter で LUT 自体の合成を定義。任意 texture の自動 lerp とはしない |
| Samples / MipCount / AA 手法 | 品質・Pipeline 設定として扱い、Volume で補間しない |

一般の bool を「Effect のフェード」に使わない。境界での滑らかな開始・抑制は、Effect ごとの中立値で表現する。

| Effect | 中立値と実行判定 |
|---|---|
| Bloom | `strength=0`。既存の合成係数をそのまま利用 |
| Motion Blur | `shutterFraction=0`。既存の enabled は解決結果から導出 |
| DOF | 新設の `amount=0`。物理 CoC に amount を掛け、0 で無処理。焦点距離等は有効な既定値を保持 |
| Exposure | 出力に必要な設定。通常 Effect と同じ「削除」は設けない。Auto/Manual は離散 mode |
| Color Grading（将来） | identity の各演算、または専用 LUT contribution=0 |

「この Volume で Bloom を消す」は strength=0 の Override を作る。「Block をミュート」は継承へ戻す。
Effect 追加 UI は primary amount の Override を有効にして開始し、それ以外を勝手に全チェックしない。
Exposure の追加は例外として CompensationEV を選択し、mode を勝手に Override しない。
Volume alpha に加えて全 Effect 共通の opacity を掛ける仕組みは設けず、二重フェードを避ける。
DOF は amount と光学値を同時に変えれば非線形な見た目になるため、厳密な光学値間遷移は amount=1 で行う。

Auto/Manual mode を距離境界で切り替えると段差が出得る。初版の通常演出は Auto を維持して
補正・EV 上下限を混ぜる。Manual→Auto は直前の固定露出を適応の初期値へ使い、
Auto→Manual は指定の manualEV100 に切り替える。CVar で Auto を停止後に再開する場合も再 seed する。
離散 mode の意味そのものを隠さず、連続 Auto/Manual クロスフェードは別機能とする。

Project default は現在の設定値（Bloom 0.04、既存 AutoExposure、DOF/MB OFF）を引き継ぐ。
「Effect の数学的な中立値」と「プロジェクトが採用する既定の見た目」は別に定義する。

## 7. カメラ・品質・CVar の境界

PPV が扱うのは画作りの値。レンダー方式、AA/upscaler 選択、解像度、サンプル数、RT/GI の方式は
RenderPipeline / quality の責務とする。AO/SSR 等を将来 Volume で制御しても、画作りの値だけを明示的に追加する。
Fog の密度や照明環境まで初版 PP SettingsSet に統合しない。

DOF の focus/fStop は Volume の設定で上書きできる。投影を決める FOV/sensor/focal length の正本は Camera とし、
Volume 内へ入っただけで投影が変わる設計にはしない。
現行 Camera は FOV のみなので、初版の adapter は既存 DOF の focalLength/sensorWidth を View 基底値から引き継ぐ。
物理 Camera 導入時に投影と光学値を統一する。fStop 変更が露出へ自動連動するとは扱わない。

`r.Bloom 0` 等の kill switch と View の ShowFlags は最終制限として維持する。
既存 `r.DOF 2` / `r.MotionBlur 2` は開発用強制値であり、ShowFlags を越えない。
強制 On は DOF.amount=1 / MB.shutterFraction=指定 CVar 値まで書き換える。
Auto mode での `r.AutoExposure 0` は初版では現行互換の固定線形 exposure=1 に落とす。
Manual mode の manualEV100 はこの CVar に関係なく有効とする。
この強制値も診断に表示する。通常の固定露出の指定には Manual mode を使う。
PIE の `applyShowFlags=false` は従来どおり保存した editor のトグルを保持して無視する。
Exposure と Tonemap は最低限の出力変換として残し、現行の PostProcessing 親フラグの範囲を無断で広げない。

画作り CVar を各 Pass で読む経路は廃止し、互換の debug override としてフレーム入力の確定時に一度読む。
Quality 上限は解決後に適用し、編集元 SettingsSet へ書き戻さない。抑制理由と実効値を診断可能にする。
初版4効果と Tonemap の quality / kill switch / 出力選択も同じ同期点で取得し、
値だけでなく、その時点で確定できる実効 gate を snapshot に含める。

## 8. 描画への接続と Effect 拡張

描画入力の統一では既存順序を維持する。

```text
Taa node → SSR color capture → DOF → MotionBlur → Bloom
         → 外部 Upscaler（有効な場合）→ Exposure → Tonemap → FXAA → editor overlays
```

実際には外部 Upscaler 使用時に通常の TAA が省かれる。現行コードでは DOF/MB/Bloom が
外部 Upscaler より前にあるため、この地点を無条件に「temporal resolve 後」と呼ばない。
SSR の反射色履歴は DOF/MB/Bloom と画面演出を混ぜる前に確保する契約を守る。
この配置の画質最適化は PPV の導入とは別に画像比較して決める。

Volume 接続時には **自動露出の測光元を Bloom 前に分離する**。現状の「Bloom が低強度なので合成後を測ってよい」という前提は、
Volume が強い Bloom を許すと成立しない。DOF/MB 後・Bloom 前の HDR を `ExposureMeteringColorProduct` として保持し、
Output はそれを計測して最終色へ露出を適用する。内部解像度で計測してよく、寸法は texture desc から取得する。
Main 以外でこの product が無い場合は従来どおり呼出側の HDR を使う。Optional 宣言と Output 能力への引数を明示する。
この変更は AutoExposure の見た目を変える可能性があるため、旧画像との完全一致を移行条件にはしない。

SettingsSet 内の表示順や Volume Priority から Pipeline Recipe を作り直さない。
設定が変わるたびに PSO や Pipeline を再生成せず、解決済み値と IsActive に応じて既存ノードが Pass を積む。
標準 Effect を大量の独立 fullscreen pass に分解する必要もない。将来の色調補正等は適切な既存 Pass へ統合できる。

独自 Effect の挿入には次の slot を明示し、既存ノードを必要な責務単位で分割して Recipe の宣言検証を通す。
初版から少なくとも `HdrBeforeLens` を提供する。そのため SSR color capture を独立した前段へ分け、
capture → custom slot → lens の順序を宣言する。他の slot の公開は対応する分割・検証と一緒に行う。

| Slot（提案） | 入力契約 |
|---|---|
| `HdrBeforeLens` | SSR capture 後・DOF 前、内部解像度・プリ露出済み linear HDR。外部 temporal resolve は未実行の場合がある |
| `HdrBeforeTonemap` | Upscale 後・Tonemap 前、出力解像度・プリ露出済み linear HDR。測光元は上流の別 product |
| `LdrBeforeFxaa` | 現行 Tonemap の sRGB OETF 適用後・FXAA/overlay 前、出力解像度。FXAA 用 alpha luma を再生成する |

Custom Effect の登録は parameter descriptor と renderer adapter を分ける。
`HdrBeforeTonemap` の公開時は Output 内の fallback resample も前段へ分離し、
外部 Upscaler 不在・RenderScale<1 でも出力解像度を確定してから slot を実行する。
adapter は入力 product、slot、前後依存、内部/出力解像度、色空間、履歴要否、非対応分岐を宣言する。
深度/法線は出力色と同解像度・同ジッタとは限らないので、対応する UV/extent 契約も必要。
同 slot 内の順序は Recipe の Before/After で決め、SettingsSet に全体の並べ替え権限を持たせない。

GPU 実行は `IRenderPipelineNode` / RenderGraph に載せ、未宣言 resource の取得を許可しない。
異なる shader/material はパラメータ同士を混ぜない。初版は同一 EffectTypeId の設定合成後に一度実行し、
同型 Effect の複数インスタンスは将来の明示 InstanceKey + Recipe 拡張として扱う。
登録世代変更・plugin unload は既存 Pipeline rebuild の契約へ接続し、実行中 snapshot がコード/資源を参照している間は保持する。

## 9. Snapshot・寿命・履歴

RenderIntegration に `CaptureViewportRenderInput` 相当の結線を置く。
EngineLoop の現在の Capture 位置で camera/base settings/scene を一度読み、**その camera と scene** で
PP を解決して CapturedView をまとめて発行する。解決後に Camera を読み直す二段処理にはしない。
`ViewportContext::Settings()` に合成結果を書き戻すと翌フレームの基底が汚れるため、解決先は別領域とする。

`RenderView` は解決済み設定だけを受け取り、Prefab / Component / Transform へ遡らない。
Prefab 更新の伝播・Component 編集では新しい不変 CPU 設定を同期点で公開し、描画中の値を変更しない。
snapshot が参照する texture/resource はフレーム/GPU の使用完了まで pin する。
参照資源の reload 中は同じ asset の旧 ready 世代を使い、初回や別 asset への変更で未 ready なら
descriptor の明示した fallback を使い、理由を表示する。
CPU payload の寿命は snapshot/lease の解放まで、GPU resource の解放は最終利用 fence 完了までと分ける。

同じ World を描く複数 View は Volume レコードと不変入力設定を共有してよいが、解決先と履歴は共有しない。
EditorWorld / GameWorld / PreviewScene のレコードは混ぜない。プレビューは ExplicitOnly を既定とし、
明示 SettingsSet と固定露出を使用する。World の Volume へ参加する操作は明示する。

通常の Weight/位置/連続パラメータ変化で全 temporal history をリセットしない。
カメラカット・Scene 変更・リサイズは、現行の epoch を進める一括無効化契約を維持。Effect の無効化→再有効化、
shader/algorithm 世代変更、離散 mode 変更には該当する Effect の履歴だけを無効化/再初期化する。
初版で局所 invalidation が足りない場合は履歴基盤への追加として実装し、毎フレーム全体 epoch を進める代替は使わない。
特に Auto→Manual→Auto は同じ全体 epoch でも露出適応を再 seed する。
現行 XeSS の reset 判定は epoch を見ていないため、外部 Upscaler を含めたカメラカットの保証には
その経路への epoch 伝搬も必要。これは既存の不足として移行時の検証対象に含める。

## 10. Editor と診断

Volume inspector は Shape / Blend と SettingsSet editor を表示する。
Volume / Camera / Project 設定で共通の SettingsSet editor を使い、Effect の追加・削除・コピー、
項目 Override、Reset value、Clear override、Suppress effect を用意する。
既存 Prefab のテンプレート編集・配置先差分・Apply/Revert の表示へ統合する。
Prefab 差分の表示と、PPV の項目 Override checkbox を区別する。
既存の編集 session、Undo、DetailPanel の値 editor / asset picker を再利用する。

View の「Resolved Post Process」には次を表示する。

- 有効な Volume と、距離・spatial・Weight・実効 alpha・適用順。
- パラメータの基底値、各 Override の入力と alpha、最終値。単に「勝者一件」とは表示しない。
- ShowFlags、quality、非対応 projection/branch、未 ready asset による実行抑制理由。
- 適用 Trigger、対象 Scene、入力 SettingsSet の更新世代と参照資源の世代。

寄与追跡の詳細データは診断時だけ収集する。
Volume の形状と BlendDistance の外縁を gizmo で表示し、Override 項目だけの検索を可能にする。
これを初期機能に含める。重なる Volume の問題を数値で説明できることが操作性の要になる。

Sequencer の初版対象は top-level の `Volume.Weight`（Keyable）。
現行 SequencePropertyResolver は任意の入れ子値を追跡しないため、SettingsSet の
`Effect.Field.Value` をそのまま Keyable と宣言するだけでは対応できない。
個別パラメータのアニメーションは安定 Field ID の binding API と View runtime layer を追加してから公開する。

## 11. 実装の分割と受入条件

1. **描画入力の統一**: 登録型 / SettingsSet / Resolver / Snapshot / Capture 結線を先に作る（§3-3）。
   Volume 無しの Project defaults + View base + 捕捉済み controls で Bloom・Exposure・DOF・MotionBlur・Tonemap を移す。
   対象 Node/Pass の設定入口を揃え、旧 RenderViewSettings の PP メンバー、Pass の可変設定と今回の PP 設定に関する直接 CVar 読取りを削除する。
   Preview/thumbnail/debug/テストの呼出側も移す。外部 module の型登録と Snapshot 読取り、非 POD の寿命をここで検証する。
   この段階では描画順と測光元は維持し、設定の所有・輸送変更だけによる画像差が無いことを確認する。
2. **Volume と Authoring**: Effect schema の Component 保存 / Binder / 空間選択・合成を接続する。
   同じ SettingsSet editor と寄与表示、Global/Sphere/Box、Volume.Weight を提供する。
   Component 保存・Prefab・SceneSync・cook とネストした asset 参照をここで通す。
   EffectTypeId を使う Prefab 差分と Undo を整備し、テンプレート更新時に未編集の設定が伝播することを確認する。
   強い Bloom を許す前に §8 の測光元分離を実装する。
   組み込みと同じ API で外部 module のサンプル Effect を登録し、保存から `HdrBeforeLens` への挿入まで確認する。
3. **運用**: Camera の SettingsSet、View 宛て runtime override handle（作成・更新・破棄）、
   reload・Undo・複数 View・PIE・プレビューの整備。Color Grading/LUT は renderer 側の機能実装も含めて別途追加する。
4. **拡張の整備**: 未知 schema の無損失保存、追加 slot の node 分割、配布用 custom Effect SDK、
   任意パラメータの Sequencer binding。TAA/XeSS の配置変更はここでも独立に検証する。

受入時には、少なくとも次を検証する（本提案では実行していない）。

- 純粋 Resolver: inside/境界/B=0/外側、weight=0/1、mask、未指定項目、同 Priority、
  上記 0.25 の合成例、逆順との差、毎フレーム基底へ戻ること、無効入力。
- 中立値: Volume 出入りで Bloom/DOF/MB が不連続に出現しないこと、Suppress と Block mute の違い。
- Integration: 2 View の異なる解決値、Preview/PIE 分離、親の非表示・削除・unload、
  capture 後の編集が次フレームだけに反映されること、旧 asset 世代の寿命。
- 入力統一: 2 View で Bloom/露出を独立に変え、他方の値や履歴を汚さないこと。次フレームは基底から再計算すること。
  CVar の既定値が authoring の設定を消さないこと、同じフレームでは全 View が同じ捕捉済み controls を使うこと。
  Auto 停止中の Manual、Tonemap の Follow/強制、PolicyOnly の Volume override 拒否、Graph callback の入力寿命。
- Authoring: Component の保存・再読込・cook と同じ解決結果、Prefab/SceneSync、入れ子の型付き asset 依存、
  値を保持した Override OFF、Prefab の編集伝播・項目差分・Apply/Revert・Undo、未知 schema 時の保存拒否。
  Effect の追加・並べ替え・削除時に別 Effect の差分へ誤適用しないこと、値と OverrideMask の継承が独立すること。
- Renderer: 固定露出・Volume 無しで従来画像と一致、測光元分離による自動露出の差を確認、DOF/MB の既存 GPU テスト、
  Auto/Manual、ShowFlags/CVar、カメラカット、Effect 再有効化、内部/出力解像度が異なる経路。
- 性能: Volume 候補数と Override 数に対する CPU 時間、定常時の確保数、
  無効 Effect の Pass 数ゼロ、パラメータ変更だけで Pipeline rebuild が起きないこと。
- 拡張: Engine の集約型を編集せず外部 Effect を追加できること、重複 ID と型不整合の拒否、
  非 POD 設定（String/可変長 Curve/所有参照）のコピー・破棄・合成、slot キャッシュの世代更新、
  使用中 snapshot の不変性、Plugin 更新/unload 時のコード・資源寿命。

初版の完了条件は「Volume を置ける」ではなく、**その場で設定し、必要なら Prefab として再利用でき、項目だけ上書きでき、
その View がその値になった理由を確認できる**こと。
