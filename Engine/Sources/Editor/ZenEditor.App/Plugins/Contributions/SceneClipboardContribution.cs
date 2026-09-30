using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Entities;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// シーン選択のコピー(Ctrl+C)/ 貼り付け(Ctrl+V)。中身は <see cref="EntityClipboard"/>(コピーの時点の写し・Prefab の配置は
    /// 配置ごと・id は貼り先の採番・参照の付け替え)。条件は <see cref="SceneDuplicateContribution"/> と同じ(ビューポート /
    /// Outliner / どのパネルにも属さないとき)。Outliner の右クリックメニューにも載せる。
    ///
    /// 貼り先: 選択中のエンティティがあれば、その先頭の直後(同じ親の下)。無ければレベルのルートの末尾。
    /// **貼り付けと選択の変更は 1 つの Undo**(選択の変更だけが別エントリに積まれると、Ctrl+Z 1 回で選択だけが戻る)。
    /// </summary>
    internal sealed class SceneClipboardContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly ISelectionService _selection;
        private readonly ISceneService _scene;
        private readonly EntityFactory _factory;
        private readonly IClipboardService _clipboard;
        private readonly ILogService _log;

        public SceneClipboardContribution(
            ICommandRegistry commands, IKeymap keymap, IMenuService menus, ISelectionService selection, ISceneService scene,
            EntityFactory factory, IClipboardService clipboard, ILogService log)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _selection = selection;
            _scene = scene;
            _factory = factory;
            _clipboard = clipboard;
            _log = log;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Scene.Copy",
                Title = "Copy",
                Category = "Scene",
                CanExecute = _ => _scene.ActiveDocument != null && SelectedEntities().Count > 0,
                Execute = _ => Copy(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Scene.Paste",
                Title = "Paste",
                Category = "Scene",
                CanExecute = _ => _scene.ActiveDocument != null,
                Execute = ctx => { _ = PasteAsync(); },
            });
            foreach ((string key, string command) in new[] { ("C", "Scene.Copy"), ("V", "Scene.Paste") })
            {
                _keymap.Add(new KeyBinding
                {
                    Chord = new KeyChord(ModKeys.Ctrl, key),
                    CommandId = command,
                    When = ctx => ctx.Keys.GetString("focusedPanel") is not { Length: > 0 } panel
                        || panel == ZenEditor.App.Views.ViewportView.ViewportScopeName
                        || panel == "Outliner",
                });
            }
            _menus.Menu(MenuIds.OutlinerContextMenu).Section("Edit").Add("Scene.Copy").Add("Scene.Paste");
        }

        private List<Entity> SelectedEntities() => _selection.Selection.OfType<Entity>().ToList();

        private void Copy()
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return;
            }
            string? text = EntityClipboard.Copy(document, SelectedEntities(), _factory, out int skipped);
            if (skipped > 0)
            {
                _log.Log(LogLevel.Warning,
                    $"Prefab インスタンスの中のエンティティ {skipped} 個はコピーしませんでした" +
                    "(インスタンスの一部だけはコピーできません。配置のルートを選ぶと配置ごとコピーします)。",
                    category: "Scene");
            }
            if (text != null)
            {
                _ = _clipboard.SetTextAsync(text);
            }
        }

        private async Task PasteAsync()
        {
            // 貼り先は**実行した時点**で決める(クリップボードを待つ間にドキュメントや選択が変わっても、押したときの場所へ)。
            if (_scene.ActiveDocument is not { } document)
            {
                return;
            }
            (EntityId parent, int index) = PastePlace(document);
            string? text = await _clipboard.GetTextAsync();
            if (!EntityClipboard.IsPayload(text))
            {
                return;
            }
            if (!ReferenceEquals(_scene.ActiveDocument, document))
            {
                _log.Log(LogLevel.Warning, "貼り付けの途中で開いているレベルが変わったため、貼り付けをやめました。", category: "Scene");
                return;
            }
            if (parent.IsValid && !document.Index.TryGetEntity(parent, out _))
            {
                (parent, index) = (EntityId.None, document.Asset.Entities.Count); // 待つ間に貼り先の親が消えた = ルートへ
            }
            index = Math.Min(index, parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                ? parentEntity.Children.Count : document.Asset.Entities.Count);
            EntityDuplication.Result? result;
            using (document.Undo.BeginScope("Paste"))
            {
                result = EntityClipboard.Paste(document, text!, parent, index, _factory);
                if (result is { Duplicates.Count: > 0 })
                {
                    _selection.SetSelection(result.Duplicates, this);
                }
            }
            if (result == null)
            {
                _log.Log(LogLevel.Warning, "クリップボードの内容を貼り付けられませんでした(形式が違うか壊れています)。", category: "Scene");
            }
            else if (result.SkippedDerived > 0)
            {
                _log.Log(LogLevel.Warning,
                    $"{result.SkippedDerived} 個を貼り付けられませんでした(Prefab が読み込めません)。", category: "Scene");
            }
        }

        // 貼り先: 選択の先頭の直後(同じ親の下)。無ければルートの末尾。
        private (EntityId Parent, int Index) PastePlace(EntityDocument document)
        {
            EntityId parent = EntityId.None;
            int index = document.Asset.Entities.Count;
            if (document.TopMost(SelectedEntities()).FirstOrDefault() is { } anchor && document.Index.TryGetEntity(anchor.Id, out _))
            {
                parent = document.Index.ParentOf(anchor.Id);
                IList<Entity> siblings = parent.IsValid && document.Index.TryGetEntity(parent, out Entity owner)
                    ? owner.Children : document.Asset.Entities;
                index = siblings.IndexOf(anchor) + 1;
            }
            return (parent, index);
        }
    }
}
