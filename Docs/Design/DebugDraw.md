# デバッグ描画(線・球・箱・矢印)

線・球・箱・視錐台・矢印を、数フレーム〜数秒だけ画面に出す仕組み。コンポーネントの配置ギズモ(ComponentVisualizer.md)、
編集用の可視化(ComponentEditVisualizer.md)、プレビューの骨・コリジョン、ナビメッシュの線、ゲームのスクリプトが使う。

## 1. 決まり: 線は World の描画シーンに属する

- **キュー(`DebugDrawQueue`、RenderCore)は RenderScene が 1 つずつ持つ**。グローバルの入口(シングルトン)は無い。
- **積む側は World を最初に受ける**: `DebugDraw::Line(World&, …)` 等(`ZnEngine/Debug/WorldDebugDraw.h`)/ C# の
  `DebugDraw.Line(WorldContext, …)`。World は自分の描画シーンのキューへの非所有の参照(`World::DebugDrawSink`)を持ち、
  `WorldRenderAttachment` が生成時に付け、破棄時に外す。
- **描くのはそのシーンを描くビューだけ**: `DebugDrawPass` はビューの `ctx.scene` のキューの公開済み配列だけを読む。
  ゲーム / PIE / 編集 / プレビュー / サムネイルの World は互いに混ざらない。
- **描画の添付が無い World(サーバー・描画無しのテスト)では積まずに捨てる**(誰も公開しないキューが膨らまない)。
- 以前の形(プロセスで 1 つのキュー + 線ごとの「チャネル」= シーンのアドレス、0 = 全ビュー)は廃止した。チャネルを付け忘れた線が
  全ビュー(サムネイル・プレビューを含む)へ漏れ、どの World の線かを型で表せなかったため。

## 2. 寿命と公開

- 線の寿命は秒(`duration`。0 = そのフレーム限り)。分解(球 = 3 つの大円・箱 = 12 辺・矢印 = 5 本・視錐台 = 12 辺)はキューが行う。
- 公開は **`RenderSystem::PublishDebugDraw(dt)` が生存する全 RenderScene ぶんを 1 か所で回す**(EngineLoop がゲーム側の同期点 =
  今フレームの生産者の発行より後・描画発行より前で 1 回)。World や持ち主ごとに呼ばない = プレビュー等の呼び忘れで線が溜まらない。
- `PublishFrame` は配列ごと入れ替えて公開し、秒指定の線だけ減衰して積みかけ側へ戻す。描画は公開済みの配列だけを読む
  (描画中に生産者が積んでも描いている配列は動かない。公開より後に積んだ線は次フレームに載る)。
- 用途分類(`DebugDrawCategory`)はビューのショーフラグと 1 対 1(ComponentVisualizer.md)。分類のスコープ
  (`DebugDrawCategoryScope`)はキューを受ける。

## 3. 置き場所(モジュール)

| 置き場所 | 中身 |
|---|---|
| RenderCore `ZnRenderCore/DebugDraw.h` | `DebugLineSegment`・`DebugDrawQueue`(形の分解・寿命・公開)・`DebugDrawCategoryScope`。描く側(Renderer)と積む側(Engine 以上)の両方が届く最下層 |
| Renderer | `RenderScene::DebugLines()`(所有)・`RenderSystem::PublishDebugDraw`・`DebugDrawPass`(ビューのシーンのキューを描く) |
| Engine | `World::SetDebugDrawSink / DebugDrawSink`(非所有)・`DebugDraw::*(World&, …)`(`ZnEngine/Debug/WorldDebugDraw.h`)。可視化は `IComponentVisualizer::Visualize(…, DebugDrawQueue& draw)` で描き先を受ける |
| RenderIntegration | `WorldRenderAttachment` が World の受け口を自分の RenderScene のキューへ付け外しする |
| EditorRuntime | プレビュー(骨・コリジョン)はプレビューの RenderScene のキューへ直接積む。編集用の可視化は `ComponentVisualizerDrawContext::Draw()` |

## 4. C#(interop v41)

```csharp
DebugDraw.Line(this, a, b, new Vector4(1, 0, 0, 1), seconds: 2.0f);     // Component をそのまま World として渡す
DebugDraw.Sphere(entity, center, 0.5f, DebugDraw.White);                  // Entity も渡せる
DebugDraw.Box(WorldContext.Active, center, half, rotation, color);        // Entity に紐づかない所(GameRules 等)
```

- `WorldContext` = C++ `World::RuntimeId`(プロセス内で一意・壊れた World の番号は使い回さない)。Entity / Component から暗黙に作れる
  (`WorldContext.Of`)。`WorldContext.Active` はスクリプトが今動いている World。
- スクリプトホストは**自分の知っている World(解決先 = active world と編集世界)だけ**を番号から引く。知らない番号
  (壊れた PIE の World 等)・無効な値は false(暗黙に「今の World」へ回さない)。描画の添付が無い World も false。
- 固定ステップ(FixedStep)から呼ぶ線は、秒を指定すれば描画のフレームまで残る(0 のままだと、固定ステップが走らなかった
  フレームでは出ない)。
- 未: 文字(ワールド空間のテキスト)。C++ 側にも無い。Retail で呼び出しごと消す仕組み(C# の条件付きコンパイル)は、
  C# の構成ごとのシンボルがまだ無いので入れていない。

## 5. テスト

- `RenderIntegrationTests/WorldDebugDrawRoutingTest.cpp`: 2 つの World(ゲーム役・プレビュー役)の線が自分のシーンのキューにだけ載る・
  `PublishDebugDraw` が全シーンを公開し秒指定を減衰させる・添付が外れた World / 描画の無い World は捨てる。
- `EngineTests/ComponentVisualizerPolicyTest.cpp`: 受け口の無い World は可視化しない。可視化の線は World のキューに載る。
- `ScriptingTests/ScriptDebugDrawTest.cpp`(+ `SelfTest/DebugDrawProbeScript.cs`): C# から Component / Entity / Active を渡して積む・
  形の分解・秒・深度の指定・無効 / 知らない World / 受け口の外れた World は false・別の World のキューへ出ない。
