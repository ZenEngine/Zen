using Avalonia.Controls;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;

namespace ZenEditor.MaterialEditor.Integration
{
    public static class MaterialEditorLauncher
    {
        public static Window OpenNew(Window? owner, IUndoService? undo = null)
        {
            MaterialGraph graph = CreateSampleGraph();
            return Open(owner, "Material Editor - Zen", graph, asset: null, undo);
        }

        public static Window OpenAsset(Window? owner, string virtualPath, MaterialAsset asset, IUndoService? undo = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Material Editor - Zen"
                : $"Material Editor - {System.IO.Path.GetFileNameWithoutExtension(virtualPath)}";
            return Open(owner, title, asset.ToGraph(), asset, undo);
        }

        private static Window Open(
            Window? owner,
            string title,
            MaterialGraph graph,
            MaterialAsset? asset,
            IUndoService? undo)
        {
            var window = new Window
            {
                Title = title,
                Width = 1140,
                Height = 700,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new MaterialEditorView
                {
                    DataContext = new MaterialGraphViewModel(
                        graph,
                        new SlangValidator(),
                        undo,
                        asset),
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

        private static MaterialGraph CreateSampleGraph()
        {
            var graph = new MaterialGraph();
            var constant = new ConstantNode { Value = 0.5f, EditorX = 120, EditorY = 180 };
            graph.Add(constant);
            graph.Connect(constant.Outputs[0], graph.Output.BaseColor);
            return graph;
        }
    }
}
