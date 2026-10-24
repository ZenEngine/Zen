# Sampler Feedback(MinMip)

起草 2026-10-04。D3D12 の Sampler Feedback を RHI に足し、**GPU のテクスチャユニットが実際に選んだ mip** で Zen 側の mip の式を
検算する。今の用途はテスト・診断。ストリーミングの要求をフィードバックで決める(VideoMemoryBudget.md §5.5 の「GPU 側の
フィードバックは後段」)のはまだ先で、この文書はその土台の契約だけを書く。

## 1. RHI の契約(D3D12 のみ。Null は非対応として振る舞う)

| API | 内容 |
|---|---|
| `Device::SupportsSamplerFeedback()` | `D3D12_SAMPLER_FEEDBACK_TIER_0_9` 以上。機能フロアには含めない(false なら作れない = 呼び手は SKIP / 無効化) |
| `Device::CreateSamplerFeedback({ pairedTexture, mipRegionWidth/Height })` | 対のテクスチャ(Texture2D・配列なし)と同じ寸法・mip 数の MinMip マップ。初期レイアウト UNORDERED_ACCESS・**内容は未定義**(使う前にクリア) |
| `Device::GetSamplerFeedbackUavIndex` | bindless UAV。シェーダは `FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP>` として引き、`WriteSamplerFeedbackGrad` / `Level` で書く(compute は暗黙微分版が使えない) |
| `Device::DestroySamplerFeedback` | 資源・bindless index・クリア用 CPU ディスクリプタを遅延破棄(他の資源と同じ回収リング)。対のテクスチャより先に破棄する |
| `CommandContext::ClearSamplerFeedback` | 全領域を「触れていない」(0xFF)へ。前の使用(書き込み・デコード)との順序と、後のシェーダ書き込みとの順序はこの中で付ける |
| `CommandContext::ResolveSamplerFeedback(fb, dst, dstBefore, dstAfter)` | R8_UINT の `dst`(寸法 = `GetSamplerFeedbackResolvedSize` = 対の寸法 ÷ 領域)へデコード。値 = 領域ごとに触れた最も細かい mip。`dstBefore` = dst の直前の使い方(同じ実行内のコピー元など。初回は Undefined)と同期する |

- 領域の大きさは 4 以上の 2 冪。粗い mip を引いたサンプルはマップの**広い範囲**に記録される(2026-10-04 実測: 複数の標本を
  1 枚のマップに書くと、粗い標本が隣の領域の値を下げる)。値を標本ごとに読みたいテストは、標本ごとにクリアして書く。
- RenderGraph への組み込みはまだ無い(テストは自前のコマンドコンテキストで回す)。グラフで使うときはフィードバックマップの
  状態(UNORDERED_ACCESS 固定・デコード中だけ RESOLVE_SOURCE)を RG の外で持つか、RG の資源種に足す。

## 2. 検算で分かったこと(RendererTests `SamplerFeedbackMip`。2026-10-04・この検証機の GPU)

- **等方な勾配**: GPU が選んだ mip = ストリーミングの見積もり `TextureStreamer::MipForPixelsPerUv`
  (`floor(log2(最大辺 / 画面上の UV 1 単位のピクセル数))`)。mip 0〜5 で一致。
- **異方な勾配**: 線形サンプラは長軸で mip を決める(= 見積もりと同じ)。異方性サンプラ(16×)は短軸側へ下げる
  (長短比 2 / 4 / 8 / 16 で 3 / 2 / 1 / 0。等方なら 4)。**見積もりは画面の大きさ(等方)基準なので、斜めに見る面では
  異方性サンプラが実際に使う mip より粗い要求になりうる**(未対策。対策するなら面の傾きを見積もりに入れるか、フィードバックで補う)。
- **常駐下限のクランプ**: `WriteSamplerFeedbackGrad` の clamp 引数は、この GPU では記録に反映されない(DXIL には渡っている)。
  なので常駐 mip のクランプは**実際のサンプル**で確かめる: mip k の値が k のテクスチャを本番のヘルパー
  (`ZenMaterial.sampleBindless2DGrad` = 常駐下限 mip 表のクランプ)で 3 線形に引くと、返る値 = 使った LOD。常駐下限 0〜6 ×
  勾配 5 通りで `max(log2 L, 常駐下限)` と一致(常駐より細かい mip は使わない)。
