using Avalonia.Controls;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.UI.Services;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;

using ZenEditor.DetailPanel;
namespace ZenEditor.MaterialEditor.Integration
{
    public static class MaterialEditorLauncher
    {
        public static Window OpenNew(Window? owner, IUndoService? undo = null,
            AssetReferencePropertyEditor? assetEditor = null, IThumbnailService? thumbnails = null)
        {
            MaterialGraph graph = CreateSampleGraph();
            return Open(owner, "Material Editor - Zen", graph, asset: null, undo, assetEditor, thumbnails);
        }

        public static Window OpenAsset(Window? owner, string virtualPath, MaterialAsset asset, IUndoService? undo = null,
            AssetReferencePropertyEditor? assetEditor = null, IThumbnailService? thumbnails = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Material Editor - Zen"
                : $"Material Editor - {System.IO.Path.GetFileNameWithoutExtension(virtualPath)}";
            return Open(owner, title, asset.ToGraph(), asset, undo, assetEditor, thumbnails);
        }

        private static Window Open(
            Window? owner,
            string title,
            MaterialGraph graph,
            MaterialAsset? asset,
            IUndoService? undo,
            AssetReferencePropertyEditor? assetEditor = null,
            IThumbnailService? thumbnails = null)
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
                    AssetEditor = assetEditor,
                    DataContext = new MaterialGraphViewModel(
                        graph,
                        new SlangValidator(),
                        undo,
                        asset,
                        thumbnails),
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
