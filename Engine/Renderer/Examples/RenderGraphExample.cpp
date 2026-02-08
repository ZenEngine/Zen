#include "ZnRenderer/RenderGraph/RenderGraph.h"
#include "ZnRenderer/RenderGraph/RenderGraphBuilder.h"
#include <iostream>

/**
 * RenderGraphの簡単な使用例
 * 
 * このサンプルでは、基本的なレンダーグラフの構築方法を示します。
 * 実際のNVRHIデバイスがない環境でも、APIの使用パターンを確認できます。
 */

void ExampleBasicRenderGraph()
{
    std::cout << "=== Basic RenderGraph Example ===" << std::endl;
    
    // Note: 実際の環境では、NVRHIデバイスを作成する必要があります
    // nvrhi::IDevice* device = CreateDevice();
    // Zen::RenderGraph renderGraph(device);
    
    std::cout << "1. RenderGraphを作成" << std::endl;
    std::cout << "   Zen::RenderGraph renderGraph(device);" << std::endl;
    std::cout << std::endl;
    
    std::cout << "2. シンプルなクリアパスを追加" << std::endl;
    std::cout << "   renderGraph.AddPass(\"ClearPass\", [](builder) {" << std::endl;
    std::cout << "       // カラーバッファを作成" << std::endl;
    std::cout << "       auto colorBuffer = builder.CreateTexture(...);" << std::endl;
    std::cout << "       builder.WriteTexture(colorBuffer, RenderTarget);" << std::endl;
    std::cout << "   });" << std::endl;
    std::cout << std::endl;
    
    std::cout << "3. ジオメトリパスを追加（前のパスのリソースを使用）" << std::endl;
    std::cout << "   renderGraph.AddPass(\"GeometryPass\", [](builder) {" << std::endl;
    std::cout << "       // 前のパスのリソースを参照" << std::endl;
    std::cout << "       builder.ReadTexture(colorBuffer, ShaderResource);" << std::endl;
    std::cout << "       builder.WriteTexture(colorBuffer, RenderTarget);" << std::endl;
    std::cout << "   });" << std::endl;
    std::cout << std::endl;
    
    std::cout << "4. グラフをコンパイルして実行" << std::endl;
    std::cout << "   renderGraph.Compile();" << std::endl;
    std::cout << "   renderGraph.Execute(commandList);" << std::endl;
    std::cout << std::endl;
}

void ExampleDeferredRendering()
{
    std::cout << "=== Deferred Rendering Example ===" << std::endl;
    std::cout << std::endl;
    
    std::cout << "Deferred Renderingパイプライン:" << std::endl;
    std::cout << "1. GBufferパス - ジオメトリ情報を複数のレンダーターゲットに描画" << std::endl;
    std::cout << "   - Color (Albedo)" << std::endl;
    std::cout << "   - Normal" << std::endl;
    std::cout << "   - Depth" << std::endl;
    std::cout << std::endl;
    
    std::cout << "2. ライティングパス - GBufferを読み取り、ライティングを計算" << std::endl;
    std::cout << "   - Read: GBuffer Color, Normal, Depth" << std::endl;
    std::cout << "   - Write: Lit Color" << std::endl;
    std::cout << std::endl;
    
    std::cout << "3. ポストプロセスパス - トーンマッピング、ブルームなど" << std::endl;
    std::cout << "   - Read: Lit Color" << std::endl;
    std::cout << "   - Write: Final Output" << std::endl;
    std::cout << std::endl;
    
    std::cout << "RenderGraphが自動的に:" << std::endl;
    std::cout << "- リソースのライフタイムを管理" << std::endl;
    std::cout << "- 正しい実行順序を決定" << std::endl;
    std::cout << "- リソース状態遷移を挿入" << std::endl;
    std::cout << "- 未使用のリソース/パスを削除" << std::endl;
    std::cout << std::endl;
}

void ExampleResourceManagement()
{
    std::cout << "=== Resource Management Example ===" << std::endl;
    std::cout << std::endl;
    
    std::cout << "リソースタイプ:" << std::endl;
    std::cout << "1. Transient (一時的)" << std::endl;
    std::cout << "   - グラフ内でのみ存在" << std::endl;
    std::cout << "   - 自動的に作成・破棄される" << std::endl;
    std::cout << "   - メモリを効率的に再利用可能" << std::endl;
    std::cout << std::endl;
    
    std::cout << "2. Imported (インポート)" << std::endl;
    std::cout << "   - グラフ外で作成されたリソース" << std::endl;
    std::cout << "   - 例: 前のフレームの結果、UI要素" << std::endl;
    std::cout << std::endl;
    
    std::cout << "3. Exported (エクスポート)" << std::endl;
    std::cout << "   - グラフ外で使用するためのリソース" << std::endl;
    std::cout << "   - 例: 最終出力、次のフレーム用" << std::endl;
    std::cout << std::endl;
    
    std::cout << "利点:" << std::endl;
    std::cout << "- 手動のリソース管理が不要" << std::endl;
    std::cout << "- メモリリークの防止" << std::endl;
    std::cout << "- 最適なメモリ使用量" << std::endl;
    std::cout << std::endl;
}

void ExampleRenderGraphFeatures()
{
    std::cout << "=== RenderGraph Features ===" << std::endl;
    std::cout << std::endl;
    
    std::cout << "主な機能:" << std::endl;
    std::cout << std::endl;
    
    std::cout << "1. 自動依存関係解析" << std::endl;
    std::cout << "   - パス間のリソース依存を追跡" << std::endl;
    std::cout << "   - 正しい実行順序を決定" << std::endl;
    std::cout << "   - Read-After-Write (RAW) ハザードを回避" << std::endl;
    std::cout << std::endl;
    
    std::cout << "2. パスカリング" << std::endl;
    std::cout << "   - 最終出力に寄与しないパスを削除" << std::endl;
    std::cout << "   - デバッグビジュアライゼーションの選択的無効化" << std::endl;
    std::cout << std::endl;
    
    std::cout << "3. リソース状態管理" << std::endl;
    std::cout << "   - 自動的にバリア/トランジションを挿入" << std::endl;
    std::cout << "   - アクセスフラグに基づいて状態を決定" << std::endl;
    std::cout << std::endl;
    
    std::cout << "4. メモリ最適化（将来実装）" << std::endl;
    std::cout << "   - リソースエイリアシング" << std::endl;
    std::cout << "   - ライフタイムが重ならないリソースで同じメモリを共有" << std::endl;
    std::cout << std::endl;
    
    std::cout << "5. デバッグサポート" << std::endl;
    std::cout << "   - リソース名とパス名でのトラッキング" << std::endl;
    std::cout << "   - グラフ構造の可視化（将来実装）" << std::endl;
    std::cout << std::endl;
}

int32_t main()
{
    std::cout << "========================================" << std::endl;
    std::cout << "Zen RenderGraph サンプル" << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << std::endl;
    
    ExampleBasicRenderGraph();
    std::cout << "----------------------------------------" << std::endl;
    std::cout << std::endl;
    
    ExampleDeferredRendering();
    std::cout << "----------------------------------------" << std::endl;
    std::cout << std::endl;
    
    ExampleResourceManagement();
    std::cout << "----------------------------------------" << std::endl;
    std::cout << std::endl;
    
    ExampleRenderGraphFeatures();
    std::cout << "----------------------------------------" << std::endl;
    std::cout << std::endl;
    
    std::cout << "詳細なドキュメント: Docs/RenderGraph.md" << std::endl;
    std::cout << std::endl;
    
    return 0;
}
