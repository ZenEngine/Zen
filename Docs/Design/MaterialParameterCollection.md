# Material Parameter Collection

状態: **実装済(2026-09-27)・実機目視未**。アセット型 / cook / ノード / 生成 Slang / ランタイム(Res + GPU バッファ + 結線)/
C# API / テスト(editor 3 本・EngineTests 3 本)。UE の Material Parameter Collection と同形。

## 0. 何か

名前付きのスカラ/ベクトルパラメータの集まり(アセット)。複数のマテリアルが **Collection Parameter** ノードで同じ値を参照し、
値はランタイムに C# から名前で書き換えると、参照する**全マテリアル**に次フレームの描画から効く(チーム色・濡れ・時刻など)。

## 1. データの通り道

| 層 | 実体 |
|---|---|
| アセット(編集) | `ZenEditor.Material/MaterialParameterCollectionAsset.cs`(`[AssetType("Zen.MaterialParameterCollection")]`)。`ScalarParameters`(Name/DefaultValue)+ `VectorParameters`(Name/DefaultValue XYZW)。`ParameterId` は任意(空なら cook が種別+名前から決定的に採番)。New Asset に出る(`MaterialParameterCollectionFactory`)。 |
| エディタ | `ZenEditor.App/AssetEditors/MaterialParameterCollectionEditorProvider.cs`(Details のみのタブ。Terrain と同じ最小構成)。保存 → 再 cook → 参照マテリアルの再結線は既存の鎖。 |
| cook | `MaterialParameterCollectionCooker` → `MaterialParameterCollectionProduct`(`Products/MaterialParameterCollectionProduct.h`): `parameters`(name / parameterId / registerIndex / componentCount)+ `defaults`(float × 4 × レジスタ数)。**1 パラメータ = 1 float4 レジスタ**(スカラは x)。並び = スカラ → ベクトル(宣言順)。同名は後の行を捨てて警告。 |
| ランタイム資産 | `ResMaterialParameterCollection`(Engine): 表 + **現在値**(所有コピー)+ 世代。`FindParameter(name / id)` / `SetScalar` / `SetVector` / `GetValue`(Set で世代が進む)。 |
| ノード | `Model/Nodes/CollectionParameterNode.cs`: `Collection`(HardAssetId)+ `ParameterName`。出力 RGBA/RGB/R/G/B/A(スカラは R)。 |
| 生成 Slang | `CollectionParamExpr` → `GeneratedMaterialParams` の `uint cN;`(宣言順 = p → t → c)+ `loadCollectionParameter(params.cN)`(`Scene/ZenMaterial.slang`)。同じ(コレクション, 名前)は 1 欄へ集約。名前は生成ソースに現れない = SourceHash/PSO 不変。 |
| マテリアル product | `MaterialProduct` **Field 16** `collections`(`MaterialProductCollectionRef { offsetInBlock, collection, parameterName }`)。コレクションは **Hard import**(閉包に入る)。パラメータブロックの欄は 0xFFFFFFFF で焼く。golden fixture(C#/C++)は 2026-09-27 更新。 |
| GPU | `ZnRenderer/MaterialCollectionBuffer`(RenderSystem 所有・全シーン共有): **固定容量 4096 float4(64KB)を ctor で生成 = SRV index が安定**。`Allocate` / `Write`(dirty 範囲)/ `Flush(graph)`(staging → CopyBuffer → 順序づけ専用パス。MaterialSystem と同型)。CollectNode::PrepareScene が MaterialSystem::Flush の直後に Flush。 |
| 参照欄のパック | `PackMaterialCollectionRef(srv, register)`: 下位 20bit = SRV / 上位 12bit = レジスタ。未解決 0xFFFFFFFF はシェーダが 0 を返す(決定的)。 |
| 結線 | `RenderIntegration/Private/MaterialCollectionResidency`(bridge 所有): Guid → レジスタ範囲 + TResourcePtr + 同期済み世代。`MaterialBindingCache::Resolve` がテクスチャの後に参照欄へパック値を焼く(コレクション未ロード/パラメータ名なしは警告 + 未解決)。`RenderSceneBinder::BeginFrame` → `RenderResourceBridge::SyncMaterialParameterCollections` が世代差分を Write。 |
| C# | `ZenManaged/MaterialParameterCollection.cs` `ResMaterialParameterCollection`(hard 参照型・`ResourceKind.ResMaterialParameterCollection`): `SetScalar` / `SetVector` / `TryGet` / `GetScalar`。interop **v31**(`materialCollectionSetScalar / SetVector / Get`。戻り 1 成功 / 0 未ロード(要求済み)/ -1 名前なし)。 |

## 2. 決定事項

| # | 決定 | 却下 |
|---|---|---|
| M1 | 値は**専用の固定容量バッファ**に置き、参照欄に SRV + レジスタを焼く(テクスチャ参照と同形) | MaterialSystem のブロックに置く(append-only で書き換え不可。SRV が再生成で変わり焼き込めない)/ SurfaceContext にバッファ index を足す(全テンプレートの充填点を触る) |
| M2 | 1 パラメータ = 1 float4 レジスタ(スカラも) | 4 スカラを 1 レジスタに詰める(ノード側が成分を知る必要 = 参照欄に成分ビットが要る) |
| M3 | ノードは名前で引く。解決はランタイム bind 時(cook はコレクション資産を開かない) | cook 時にレジスタを焼く(コレクション変更で全参照マテリアルの再 cook が要る) |
| M4 | 未解決は 0(決定的) | テクスチャ同様に範囲外読み |
| M5 | C# の書き込みは Res の値(CPU 正本)へ。GPU 反映は次フレームの Sync + Flush | 直接 GPU へ書く(Renderer を Engine/Scripting に見せる) |

## 3. 罠

- MaterialProduct のレイアウトが変わった(Field 16)= **golden を両言語で同時更新**(C# `MaterialProductGoldenTests` が temp へ実出力を書く → C++ `MaterialProductBlobTest` へ貼る)。`--no-build` で回すと古い定数で落ちる。
- 固定容量(4096 レジスタ)を超えると `Allocate` が失敗し、そのコレクションを参照する材質は 0 で描く(警告 1 回)。増やすなら `kMaterialCollectionSrvBits` の配分ごと見直す。
- TResourcePtr は const 参照 = スクリプトからの書き込みは `const_cast`(地形編集と同じ割り切り。`ScriptHost.cpp` の ResolveMaterialCollection)。
- Res の再ロード(保存 → 再 cook)でレジスタ数が増えたら新範囲を確保する(旧範囲はセッション中ごみ)。参照マテリアルは既存の NotifyAssetReloaded の鎖で再結線される。
- 生成器(`ZenComponentGen`)は関係なし(コンポーネントではない)。C# の hard 参照フィールド `ResMaterialParameterCollection` は他の Res* 型と同じ経路で自動ロード/ピンされる。

## 4. 後回し

- ノードのパラメータ名をコレクションの候補から選ぶ UI(今は文字列入力)。
- コレクション資産のサムネイル / 参照ビューア表示。
- 実機目視(球 2 個に同じコレクションを参照させ、C# で色を書き換えて両方が変わること)。
