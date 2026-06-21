using Avalonia.Controls;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Services;
using ZenEditor.MaterialEditor.Model;
using ZenEditor.UI;
using ZenEditor.MaterialEditor.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;

namespace ZenEditor.MaterialEditor.Integration
{
    /// <summary>マテリアルエディタ ウィンドウを開く。アセット保存層が来るまでは新規グラフを開く。</summary>
    public static class MaterialEditorLauncher
    {
        public static Window OpenNew(Window? owner)
        {
            var graph = new MaterialGraph();

            // 空だと分かりにくいので、Constant → 出力 の最小サンプルを置いておく。
            var constant = new ConstantNode { Value = 0.5f, EditorX = 120, EditorY = 180 };
            graph.Add(constant);
            graph.Connect(constant.Outputs[0], graph.Output.BaseColor);

            var window = new Window
            {
                Title = "Material Editor — Zen",
                Width = 1140,
                Height = 700,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new MaterialEditorView
                {
                    DataContext = new MaterialGraphViewModel(
                        graph, new Compiler.SlangValidator(),
                        EditorUI.Services?.GetService<IUndoService>()),
                },
            };

            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
            return window;
        }
    }
}
