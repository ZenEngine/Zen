using System;
using System.Collections.Generic;
using Avalonia.Controls;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>行ビルドに必要な依存と、変更時の再構築要求(任意で展開させたいキー付き)。</summary>
    public sealed class DetailRowContext
    {
        public required TypeRegistry Registry { get; init; }
        public required IPropertyEditorRegistry Editors { get; init; }

        /// <summary>ドキュメント変更後に全体を作り直す。引数のキーは強制展開したい行(配列追加時など)。</summary>
        public required Action<string?> RequestRebuild { get; init; }

        /// <summary>Undo/Redo サービス(注入されていれば編集を記録)。</summary>
        public IUndoService? Undo { get; init; }
    }

    /// <summary>
    /// クラス + ドキュメントから DetailRow ツリーを組む。カテゴリでグルーピングし、
    /// struct/array は子行へ展開する。配列は Add/要素 Remove、各プロパティは Reset を持つ。
    /// </summary>
    public static class DetailRowBuilder
    {
        /// <summary>単一オブジェクト用(その全フィールドを表示)。</summary>
        public static List<DetailRow> Build(DetailRowContext ctx, ZnClass cls, StructValue document) =>
            Build(ctx, ctx.Registry.GetAllFields(cls), new[] { document });

        /// <summary>複数オブジェクト用。共通フィールド + N 個のドキュメントから組む。</summary>
        public static List<DetailRow> Build(
            DetailRowContext ctx, IReadOnlyList<Property> fields, IReadOnlyList<StructValue> documents)
        {
            var categories = new List<DetailRow>();
            var byCategory = new Dictionary<string, DetailRow>();

            foreach (Property p in fields)
            {
                string cat = string.IsNullOrEmpty(p.Category) ? "General" : p.Category;
                if (!byCategory.TryGetValue(cat, out DetailRow? catRow))
                {
                    catRow = new DetailRow
                    {
                        Kind = DetailRowKind.CategoryHeader,
                        Header = cat,
                        IsExpandable = true,
                        IsExpanded = true,
                        Key = "#" + cat,
                    };
                    byCategory[cat] = catRow;
                    categories.Add(catRow);
                }

                string name = p.Name;
                var gets = new Func<PropertyValue?>[documents.Count];
                var sets = new Action<PropertyValue>[documents.Count];
                for (int i = 0; i < documents.Count; i++)
                {
                    StructValue d = documents[i];
                    gets[i] = () => d.Field(name);
                    sets[i] = v => d.Fields[name] = v;
                }
                var handle = new PropertyHandle(ctx.Registry, p, gets, sets,
                    ctx.Undo, () => ctx.RequestRebuild(null));
                catRow.Children.Add(BuildProperty(ctx, handle, depth: 1, parentKey: catRow.Key));
            }

            return categories;
        }

        private static DetailRow BuildProperty(DetailRowContext ctx, PropertyHandle handle, int depth, string parentKey)
        {
            TypeKind kind = handle.Desc.Type.Kind;
            bool isArray = kind is TypeKind.Array or TypeKind.Set;
            // 配列の要素編集・展開は単一選択時のみ(複数選択では曖昧なため畳む)。
            bool singleArray = isArray && handle.TargetCount == 1;

            // 専用エディタを持つ struct(Vector3/Color 等)はインライン葉。無ければ container は展開行。
            Control? editor = ctx.Editors.Create(handle);
            bool structExpandable = kind == TypeKind.Struct && editor == null;
            bool expandable = singleArray || structExpandable;
            string key = parentKey + "/" + handle.Desc.Name;

            var row = new DetailRow
            {
                Kind = DetailRowKind.Property,
                Depth = depth,
                Header = handle.Desc.EffectiveDisplayName,
                Handle = handle,
                Key = key,
                IsExpandable = expandable,
                IsExpanded = structExpandable, // 展開 struct は既定展開、配列は畳む
                Editor = editor,
            };

            // どのプロパティも「既定へ戻す」を持てる。既定値と異なるときだけ Reset を見せる。
            if (!handle.ReadOnly)
            {
                PropertyValue baseline = DefaultValues.ForType(ctx.Registry, handle.Desc.Type);
                void Recompute() => row.IsModified = !PropertyValueComparer.Equal(handle.Get(), baseline);
                Recompute();
                handle.Changed += Recompute;

                row.ResetAction = () =>
                {
                    handle.Set(DefaultValues.ForType(ctx.Registry, handle.Desc.Type));
                    ctx.RequestRebuild(null);
                };
            }

            if (singleArray)
            {
                ZnTypeRef elemType = handle.Desc.Type.Element!;
                row.AddAction = () =>
                {
                    (handle.Get() as ArrayValue)?.Items.Add(DefaultValues.ForType(ctx.Registry, elemType));
                    ctx.RequestRebuild(key); // 追加した要素を見せるため配列を展開する
                };
                row.ClearAction = () =>
                {
                    (handle.Get() as ArrayValue)?.Items.Clear();
                    ctx.RequestRebuild(null);
                };

                // 同配列内の from→to 移動(insert-before セマンティクス)。全要素行で共有。
                void Move(int from, int to)
                {
                    if (handle.Get() is not ArrayValue av || from < 0 || from >= av.Items.Count)
                    {
                        return;
                    }
                    PropertyValue item = av.Items[from];
                    av.Items.RemoveAt(from);
                    int dest = to > from ? to - 1 : to;
                    av.Items.Insert(System.Math.Clamp(dest, 0, av.Items.Count), item);
                    ctx.RequestRebuild(key);
                }

                int index = 0;
                foreach (PropertyHandle child in handle.Children())
                {
                    int captured = index++;
                    DetailRow elementRow = BuildProperty(ctx, child, depth + 1, key);
                    elementRow.IsArrayElement = true;
                    elementRow.ElementIndex = captured;
                    elementRow.ArrayKey = key;
                    elementRow.MoveElement = Move;
                    elementRow.RemoveAction = () =>
                    {
                        if (handle.Get() is ArrayValue av && captured < av.Items.Count)
                        {
                            av.Items.RemoveAt(captured);
                            ctx.RequestRebuild(key);
                        }
                    };
                    elementRow.InsertAction = () =>
                    {
                        if (handle.Get() is ArrayValue av)
                        {
                            int at = System.Math.Clamp(captured, 0, av.Items.Count);
                            av.Items.Insert(at, DefaultValues.ForType(ctx.Registry, elemType));
                            ctx.RequestRebuild(key);
                        }
                    };
                    elementRow.DuplicateAction = () =>
                    {
                        if (handle.Get() is ArrayValue av && captured < av.Items.Count)
                        {
                            av.Items.Insert(captured + 1, av.Items[captured].Clone());
                            ctx.RequestRebuild(key);
                        }
                    };
                    elementRow.RowMenu = BuildElementMenu(elementRow);
                    row.Children.Add(elementRow);
                }
            }
            else if (structExpandable)
            {
                foreach (PropertyHandle child in handle.Children())
                {
                    row.Children.Add(BuildProperty(ctx, child, depth + 1, key));
                }
            }

            return row;
        }

        /// <summary>配列要素行の「⋯」ボタン。押すと 挿入/複製/削除 のメニューを出す。</summary>
        private static Control BuildElementMenu(DetailRow elementRow)
        {
            var insert = new MenuItem { Header = "挿入" };
            insert.Click += (_, _) => elementRow.InsertAction?.Invoke();

            var duplicate = new MenuItem { Header = "複製" };
            duplicate.Click += (_, _) => elementRow.DuplicateAction?.Invoke();

            var delete = new MenuItem { Header = "削除" };
            delete.Click += (_, _) => elementRow.RemoveAction?.Invoke();

            var flyout = new MenuFlyout();
            flyout.Items.Add(insert);
            flyout.Items.Add(duplicate);
            flyout.Items.Add(delete);

            var button = new Button
            {
                Content = "⋯", // ⋯
                Flyout = flyout,
            };
            button.Classes.Add("rowbtn");
            return button;
        }
    }
}
