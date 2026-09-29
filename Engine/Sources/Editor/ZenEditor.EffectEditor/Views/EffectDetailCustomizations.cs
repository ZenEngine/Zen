using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Data;
using Avalonia.Layout;
using ZenEditor.AssetTools.Controls;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Effect;
using ZenEditor.EffectEditor.Properties;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.Reflection;

namespace ZenEditor.EffectEditor.Views
{
    /// <summary>
    /// 右の詳細パネル(共通の <c>DetailPanel</c>)の Effect 用 customization。通常のフィールドは <see cref="EffectDetailSpecs"/> が
    /// 渡し、ここは型の決まった欄に収まらない行だけを足す: Input の表と追加・Channel の一覧と追加・マテリアル / 参照先のピッカー・
    /// 参照先の Input の結び付け・Detach。行の値は Effect の詳細 VM へバインドする(書き込みは VM → Document の操作)。
    /// </summary>
    public sealed class EffectDetailCustomizations : IDetailCustomizationRegistry
    {
        public IReadOnlyList<IDetailCustomization> Resolve(IReadOnlyList<ZnClass> classes) =>
            classes.Count == 1 && classes[0].Id.Value.StartsWith("Effect.", System.StringComparison.Ordinal)
                ? new IDetailCustomization[] { new Customization() }
                : System.Array.Empty<IDetailCustomization>();

        private sealed class Customization : IDetailCustomization
        {
            public void CustomizeDetails(IDetailLayoutBuilder builder)
            {
                if (builder.SelectedTargets.Count != 1 || builder.SelectedTargets[0] is not EffectDetailTarget target)
                {
                    return;
                }
                switch (target.Details)
                {
                    case EffectRootDetails root:
                        Root(builder, root);
                        break;
                    case EffectRendererDetails renderer:
                    {
                        bool mesh = renderer.Kind == EffectRendererKind.Mesh;
                        if (renderer.Kind == EffectRendererKind.WaterDisplacement)
                        {
                            break; // 水面変位バッファへ描く = マテリアルを使わない
                        }
                        IDetailCategoryBuilder category = builder.EditCategory(renderer.Header);
                        if (mesh)
                        {
                            category.AddCustomRow("mesh").SortOrder(-2).NameText("Mesh")
                                .ValueContent(Picker(target.Editor, renderer, nameof(EffectRendererDetails.MeshId), target.Editor.MeshFilter,
                                    "Static mesh placed at every particle (all submeshes, one material). None = draws nothing"));
                        }
                        category.AddCustomRow("material").SortOrder(-1).NameText("Material")
                            .ValueContent(Picker(target.Editor, renderer, nameof(EffectRendererDetails.MaterialId), target.Editor.MaterialFilter,
                                mesh ? "Translucent / Additive material for the mesh. None = built-in flat particle color"
                                     : "Translucent / Additive material. Read the particle color with the Particle Color node. None = built-in round sprite"));
                        break;
                    }
                    case EffectSpawnerDetails spawner when spawner.IsFromChannel:
                        builder.EditCategory("Spawner").AddCustomRow("channel").NameText("Channel")
                            .ValueContent(Combo(spawner.ChannelChoices, spawner, nameof(EffectSpawnerDetails.Channel)));
                        break;
                    case EffectReferenceDetails reference:
                        Reference(builder, target.Editor, reference);
                        break;
                }
            }

            private static void Root(IDetailLayoutBuilder builder, EffectRootDetails root)
            {
                IDetailCategoryBuilder inputs = builder.EditCategory("Inputs", "Inputs (set from C# with Effect.SetInput)");
                foreach (EffectInputItem item in root.Inputs)
                {
                    // 1 行目 = 型・見せ方・削除、2 行目 = 既定値(値の列が狭くても切れないよう 2 段)。
                    var head = new Grid { ColumnDefinitions = new ColumnDefinitions("*,*,Auto") };
                    ComboBox type = Combo(item.TypeChoices, item, nameof(EffectInputItem.Type));
                    type.MinWidth = 0;
                    head.Children.Add(type);
                    if (item.CanBeColor)
                    {
                        ComboBox display = Combo(item.DisplayChoices, item, nameof(EffectInputItem.Display));
                        display.MinWidth = 0;
                        display.Margin = new Thickness(4, 0, 0, 0);
                        ToolTip.SetTip(display, "Value = numbers · LinearColor = color swatch + intensity");
                        Grid.SetColumn(display, 1);
                        head.Children.Add(display);
                    }
                    Button remove = IconButton("✕", "Remove this input");
                    remove.Command = item.RemoveCommand;
                    Grid.SetColumn(remove, 2);
                    head.Children.Add(remove);
                    var cell = new StackPanel { Spacing = 2, Margin = new Thickness(0, 1) };
                    cell.Children.Add(head);
                    cell.Children.Add(new EffectPropertyPresenter { Field = item.DefaultField });
                    inputs.AddCustomRow("input:" + item.Name).NameText(item.Name).ValueContent(cell);
                }
                inputs.AddCustomRow("add-input").NameText("Add").FilterString("add input")
                    .ValueContent(AddRow(root, nameof(EffectRootDetails.NewInputName), root.AddInputCommand, "+ Input"));

                IDetailCategoryBuilder channels = builder.EditCategory("Channels", "Channels (events between parts; delivered next frame)");
                foreach (EffectChannelItem item in root.Channels)
                {
                    Button remove = IconButton("✕", "Remove this channel");
                    remove.Command = item.RemoveCommand;
                    remove.HorizontalAlignment = HorizontalAlignment.Left;
                    channels.AddCustomRow("channel:" + item.Name).NameText(item.Name).ValueContent(remove);
                }
                channels.AddCustomRow("add-channel").NameText("Add").FilterString("add channel")
                    .ValueContent(AddRow(root, nameof(EffectRootDetails.NewChannelName), root.AddChannelCommand, "+ Channel"));
            }

            private static void Reference(IDetailLayoutBuilder builder, EffectEditorViewModel editor, EffectReferenceDetails reference)
            {
                IDetailCategoryBuilder main = builder.EditCategory("Reference");
                main.AddCustomRow("effect").SortOrder(-2).NameText("Effect")
                    .ValueContent(Picker(editor, reference, nameof(EffectReferenceDetails.EffectId), editor.EffectFilter,
                        "The effect to reuse (its saved content). Edit it in its own tab, or detach to edit here"));
                var summary = new TextBlock { TextWrapping = Avalonia.Media.TextWrapping.Wrap, Opacity = 0.65, FontSize = 11, VerticalAlignment = VerticalAlignment.Center };
                summary.Bind(TextBlock.TextProperty, new Binding(nameof(EffectReferenceDetails.TargetSummary)) { Source = reference });
                main.AddCustomRow("summary").SortOrder(-1).NameText(string.Empty).ValueContent(summary);

                IDetailCategoryBuilder inputs = builder.EditCategory("ReferenceInputs", "Inputs of the referenced effect");
                foreach (EffectReferenceInputItem item in reference.Inputs)
                {
                    var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4 };
                    ComboBox source = Combo(item.SourceChoices, item, nameof(EffectReferenceInputItem.Source));
                    source.MinWidth = 100;
                    ToolTip.SetTip(source, "Default = the referenced effect's default · Constant = a value for this reference · ParentInput = one of this effect's inputs");
                    row.Children.Add(source);
                    var value = new EffectPropertyPresenter { Field = item.ValueField };
                    value.Bind(Visual.IsVisibleProperty, new Binding(nameof(EffectReferenceInputItem.IsConstant)) { Source = item });
                    row.Children.Add(value);
                    ComboBox parent = Combo(item.ParentInputChoices, item, nameof(EffectReferenceInputItem.ParentInput));
                    parent.Bind(Visual.IsVisibleProperty, new Binding(nameof(EffectReferenceInputItem.IsParentInput)) { Source = item });
                    parent.PlaceholderText = "(an input of the same type)";
                    row.Children.Add(parent);
                    inputs.AddCustomRow("input:" + item.Name).NameText(item.Name).ValueContent(row);
                }

                var detach = new StackPanel { Spacing = 2 };
                var button = new Button { Content = "Detach and edit here", Command = reference.DetachCommand, HorizontalAlignment = HorizontalAlignment.Left };
                button.Classes.Add("detail-editor");
                ToolTip.SetTip(button, "Copy the referenced parts into this effect and remove the reference (changes to the original no longer apply)");
                detach.Children.Add(button);
                var status = new TextBlock { Foreground = Avalonia.Media.Brush.Parse("#E0B050"), FontSize = 11, TextWrapping = Avalonia.Media.TextWrapping.Wrap };
                status.Bind(TextBlock.TextProperty, new Binding(nameof(EffectReferenceDetails.DetachStatus)) { Source = reference });
                detach.Children.Add(status);
                builder.EditCategory("Actions").AddCustomRow("detach").FilterString("detach").WholeRowContent(detach);
            }

            // ---- 部品 ----

            private static ComboBox Combo(object items, object source, string path)
            {
                var combo = new ComboBox { ItemsSource = items as System.Collections.IEnumerable, HorizontalAlignment = HorizontalAlignment.Stretch };
                combo.Classes.Add("detail-editor");
                combo.Bind(SelectingItemsControl.SelectedItemProperty, new Binding(path) { Source = source, Mode = BindingMode.TwoWay });
                return combo;
            }

            private static Button IconButton(string glyph, string tip)
            {
                var button = new Button { Content = glyph, Classes = { "rowbtn" }, VerticalAlignment = VerticalAlignment.Center };
                ToolTip.SetTip(button, tip);
                return button;
            }

            private static Control AddRow(object source, string namePath, System.Windows.Input.ICommand command, string label)
            {
                var row = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
                var name = new TextBox { MinWidth = 0 };
                name.Classes.Add("detail-editor");
                name.Bind(TextBox.TextProperty, new Binding(namePath) { Source = source, Mode = BindingMode.TwoWay });
                row.Children.Add(name);
                var add = new Button { Content = label, Command = command, Margin = new Thickness(4, 0, 0, 0) };
                add.Classes.Add("arraybtn");
                Grid.SetColumn(add, 1);
                row.Children.Add(add);
                return row;
            }

            private static AssetPickerButton Picker(EffectEditorViewModel editor, object source, string path,
                System.Func<ZenEditor.Core.Assets.AssetRecord, bool> filter, string tip)
            {
                var picker = new AssetPickerButton
                {
                    Registry = editor.Registry,
                    Types = editor.Types,
                    Thumbnails = editor.Thumbnails,
                    Filter = filter,
                };
                picker.Bind(AssetPickerButton.SelectedIdProperty, new Binding(path) { Source = source, Mode = BindingMode.TwoWay });
                ToolTip.SetTip(picker, tip);
                return picker;
            }
        }
    }
}
