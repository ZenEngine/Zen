using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using System.Threading.Tasks;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.UiLayoutEditor.Model;

namespace ZenEditor.UiLayoutEditor.ViewModels
{
    /// <summary>
    /// UI レイアウト 1 枚の編集セッション。ウィジェットツリー(階層パネル)と、選択ノードのプロパティ
    /// (詳細パネル)を束ねる。**ツリーが真実**で、アセットの Markup は編集の度にツリーから作り直す
    /// (二重管理しない)。cook(JSON → タグ付きバイナリ)はアセットパイプライン側の仕事。
    /// </summary>
    public sealed partial class UiLayoutEditorViewModel : ObservableObject
    {
        private readonly UiLayoutAsset _asset;
        private readonly IAssetManager? _assets;

        public UiLayoutEditorViewModel(UiLayoutAsset asset, TypeRegistry registry, IAssetManager? assets = null)
        {
            _asset = asset;
            _assets = assets;
            Registry = registry;

            // 追加候補 = UiWidget を継承する型。型の真実は C++ の reflection schema なので、
            // ウィジェットを1つ増やすと(スキーマ再生成だけで)ここへ自動で現れる。
            Palette = registry.Types.Values
                .OfType<ZnClass>()
                .Where(c => c.Name != RootWidgetTypeName && DerivesFromWidget(registry, c))
                .Select(c => c.Name)
                .OrderBy(n => n, StringComparer.Ordinal)
                .ToArray();

            UiWidgetNode? root = UiLayoutJson.Parse(asset.Markup, registry, out string? error);
            Error = error;
            if (root != null)
            {
                Roots.Add(root);
                SelectedNode = root;
            }
        }

        private const string RootWidgetTypeName = "UiWidget";

        public TypeRegistry Registry { get; }

        /// <summary>ルート 1 本(ツリー表示のため collection にする)。</summary>
        public ObservableCollection<UiWidgetNode> Roots { get; } = new();

        /// <summary>追加できるウィジェット型名(スキーマ由来)。</summary>
        public IReadOnlyList<string> Palette { get; }

        /// <summary>マークアップが読めなかった理由(読めていれば null)。</summary>
        [ObservableProperty]
        public partial string? Error { get; set; }

        [ObservableProperty]
        public partial UiWidgetNode? SelectedNode { get; set; }

        /// <summary>選択が変わった(ビューが詳細パネルを差し替える)。</summary>
        public event Action<UiWidgetNode?>? SelectionChanged;

        /// <summary>ツリー/プロパティが変わり Markup を作り直した(ライブプレビューの送出点)。</summary>
        public event Action<string>? MarkupChanged;

        partial void OnSelectedNodeChanged(UiWidgetNode? value) => SelectionChanged?.Invoke(value);

        /// <summary>選択ノードの子として新しいウィジェットを追加する。</summary>
        public void AddChild(string typeName)
        {
            if (SelectedNode == null || Registry.FindClass(typeName) is not { } cls)
            {
                return;
            }
            // 初期値は C++ の初期化子(スキーマ既定)。エディタ側に「もう一つの既定値」を作らない。
            var child = new UiWidgetNode(cls, DefaultValues.ForClass(Registry, cls));
            SelectedNode.AddChild(child);
            SelectedNode.IsExpanded = true;
            SelectedNode = child;
            CommitMarkup();
        }

        /// <summary>選択ノードを削除する(ルートは消せない)。</summary>
        public void DeleteSelected()
        {
            if (SelectedNode?.Parent is not { } parent)
            {
                return;
            }
            parent.RemoveChild(SelectedNode);
            SelectedNode = parent;
            CommitMarkup();
        }

        /// <summary>ツリー → マークアップ。プロパティ編集・構造変更のたびに呼ぶ。</summary>
        public void CommitMarkup()
        {
            if (Roots.Count == 0)
            {
                return;
            }
            string markup = UiLayoutJson.Write(Roots[0]);
            _asset.Markup = markup; // ObservableProperty → セッションが dirty になる
            MarkupChanged?.Invoke(markup);
        }

        /// <summary>.znasset へ保存する(cook は cook-on-resolve 側が走らせる)。</summary>
        public Task SaveAsync() =>
            _assets != null && _asset.AssetId.IsValid ? _assets.SaveAsync(_asset) : Task.CompletedTask;

        // UiWidget 継承かを BaseId チェーンで判定する(C# 側にウィジェット型を持たないため名前で辿る)。
        private static bool DerivesFromWidget(TypeRegistry registry, ZnClass cls)
        {
            for (ZnClass? current = cls; current != null;)
            {
                if (current.BaseId is not { } baseId)
                {
                    return false;
                }
                if (baseId.Value == RootWidgetTypeName)
                {
                    return true;
                }
                current = registry.FindClass(baseId);
            }
            return false;
        }
    }
}
