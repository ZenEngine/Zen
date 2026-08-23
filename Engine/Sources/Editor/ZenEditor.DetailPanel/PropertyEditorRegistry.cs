using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Reflection;
using ZenEditor.UI;
using ZenEditor.Controls;
using LinearColor = ZenEditor.Mathematics.LinearColor;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 基本型エディタ(bool/int/float/string/enum)+ struct 専用エディタ(Vector3/Color)。
    /// 複数選択で値が割れている場合はプレースホルダ(「複数の値」)や三状態で表す。
    /// 特定型に依存した編集子(アセット参照ピッカー等)は基盤に持たず、<see cref="RegisterEditor"/> で外から差す。
    /// </summary>
    public sealed class PropertyEditorRegistry : IPropertyEditorRegistry
    {
        // 行を詰めるためのコンパクトな編集子の高さ。
        private const double EditorHeight = 22;
        private const string MultiText = "複数の値";

        private readonly Dictionary<TypeId, Func<PropertyHandle, Control>> _structEditors = new();

        // 型に依らないカスタム編集子(先勝ち)。DetailPanel は中身を知らず、ホストが登録する。
        private readonly List<Func<PropertyHandle, Control?>> _custom = new();

        public PropertyEditorRegistry()
        {
            // UE の IPropertyTypeCustomization 相当: struct id ごとに専用エディタを登録。
            RegisterStruct("Vector3", Vector3Editor);
            RegisterStruct("Color", ColorEditor);
            // LinearColor は円形 ColorPicker(短縮名と FullName 両方で対応)。
            RegisterStruct("LinearColor", LinearColorEditor);
            RegisterStruct("ZenEditor.Mathematics.LinearColor", LinearColorEditor);
            // C++ reflection スキーマ由来の数学型(フィールドは _x/_y/_z[/_w])。Vector3Editor は
            // 子フィールド数に依存しないので Quaternion(4 成分)にも流用できる(横並びスピナー)。
            RegisterStruct("Vector3f", Vector3Editor);
            // 同じ理由で 2 成分(UI ウィジェットの preferredSize / renderPivot 等)にも使える。
            RegisterStruct("Vector2f", Vector3Editor);
            // Quaternion は内部はクォータニオン(_x/_y/_z/_w)のまま、表示・編集は ZXY オイラー角(度)で行う。
            RegisterStruct("Quaternion", QuaternionEditor);
        }

        /// <summary>struct id に専用エディタを登録する(プラグインからも拡張可能)。</summary>
        public void RegisterStruct(TypeId structId, Func<PropertyHandle, Control> factory) =>
            _structEditors[structId] = factory;

        /// <summary>
        /// 型非依存のカスタム編集子を登録する。<see cref="Create"/> は組み込み判定より先に、登録順で
        /// 各ファクトリを試し、最初に非 null を返したものを使う(該当しなければ null を返し組み込みへ委ねる)。
        /// アセット参照ピッカーのような上位知識はここから差す(基盤は特定型を知らない)。
        /// </summary>
        public void RegisterEditor(Func<PropertyHandle, Control?> factory) => _custom.Add(factory);

        public Control? Create(PropertyHandle handle)
        {
            ZnTypeRef t = handle.Desc.Type;

            // まず外部登録のカスタム編集子(先勝ち)。基盤は中身を知らない。
            foreach (Func<PropertyHandle, Control?> factory in _custom)
            {
                if (factory(handle) is { } custom)
                {
                    if (handle.ReadOnly)
                    {
                        custom.IsEnabled = false;
                    }
                    return custom;
                }
            }

            Control? editor;
            if (t.Kind == TypeKind.Struct && t.StructId is { } sid &&
                _structEditors.TryGetValue(sid, out Func<PropertyHandle, Control>? f))
            {
                editor = f(handle);
            }
            else
            {
                editor = t.Kind switch
                {
                    TypeKind.Bool => BoolEditor(handle),
                    TypeKind.Int => NumberEditor(handle, isInt: true),
                    TypeKind.Float or TypeKind.Double => NumberEditor(handle, isInt: false),
                    TypeKind.String or TypeKind.Name => TextEditor(handle),
                    TypeKind.Enum => EnumEditor(handle),
                    _ => null,
                };
            }

            if (editor != null && handle.ReadOnly)
            {
                editor.IsEnabled = false;
            }
            return editor;
        }

        // ===== スカラ/enum =====

        private static Control BoolEditor(PropertyHandle h)
        {
            bool multi = h.HasMultipleValues();
            var cb = new CheckBox
            {
                IsThreeState = multi,
                IsChecked = multi ? (bool?)null : h.GetBool(), // 割れていれば「-」(indeterminate)
                MinHeight = 0,
                Padding = new Avalonia.Thickness(0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            cb.IsCheckedChanged += (_, _) =>
            {
                if (cb.IsChecked is bool b)
                {
                    h.SetBool(b);
                    cb.IsThreeState = false; // 一度確定したら通常トグルに戻す
                }
            };
            // 外部変更(ギズモ等 document 経由)の再読込。同値なら IsCheckedChanged → Set は no-op。
            h.ExternalChanged += () =>
            {
                bool m = h.HasMultipleValues();
                cb.IsThreeState = m;
                cb.IsChecked = m ? null : h.GetBool();
            };

            // Fluent CheckBox はプロパティでは綺麗に縮まないので、レイアウトごと縮小して行高に収める。
            return new LayoutTransformControl
            {
                Child = cb,
                LayoutTransform = new ScaleTransform(0.72, 0.72),
                VerticalAlignment = VerticalAlignment.Center,
                HorizontalAlignment = HorizontalAlignment.Left,
            };
        }

        private static SpinBox MakeNumber(PropertyHandle h, bool isInt, double width, string multiPlaceholder)
        {
            bool multi = h.HasMultipleValues();
            var sb = new SpinBox
            {
                MinWidth = width,
                MinHeight = 0,
                Height = EditorHeight,
                Padding = new Avalonia.Thickness(4, 0),
                FormatString = isInt ? "0" : "0.###",
                Increment = isInt ? 0.25 : 0.05, // 1px あたりの変化量(スクラブ速度)
                Value = h.GetDouble(),
                Watermark = multi ? multiPlaceholder : null,
                ValueUnset = multi,
                VerticalAlignment = VerticalAlignment.Center,
                VerticalContentAlignment = VerticalAlignment.Center,
            };
            if (h.Desc.TryGetMetaFloat("ClampMin", out double cmin) ||
                h.Desc.TryGetMetaFloat("UIMin", out cmin))
            {
                sb.Minimum = cmin;
            }
            if (h.Desc.TryGetMetaFloat("ClampMax", out double cmax) ||
                h.Desc.TryGetMetaFloat("UIMax", out cmax))
            {
                sb.Maximum = cmax;
            }
            sb.ValueChanged += v =>
            {
                if (isInt)
                {
                    h.SetInt((long)Math.Round(v));
                }
                else
                {
                    h.SetDouble(v);
                }
            };
            // 1ジェスチャ(スクラブ/編集)= ライブ編集。ドラッグ中はランタイムへ反映するが履歴は積まず、
            // 確定時(EditEnded)に「開始前→確定値」の Undo を1件だけ積む。
            sb.EditStarted += () => h.BeginLiveEdit();
            sb.EditEnded += () => h.EndLiveEdit();
            // 外部変更の再読込。Value 代入は ValueChanged を発火しない(エコーなし)。編集/スクラブ中は触らない。
            h.ExternalChanged += () =>
            {
                if (!sb.IsUserEditing)
                {
                    bool m = h.HasMultipleValues();
                    sb.ValueUnset = m;
                    if (!m)
                    {
                        sb.Value = h.GetDouble();
                    }
                }
            };
            return sb;
        }

        private static Control NumberEditor(PropertyHandle h, bool isInt) =>
            MakeNumber(h, isInt, width: 90, multiPlaceholder: MultiText);

        private static Control TextEditor(PropertyHandle h)
        {
            bool multi = h.HasMultipleValues();
            var tb = new TextBox
            {
                Text = multi ? string.Empty : h.GetString(),
                Watermark = multi ? MultiText : null,
                MinWidth = 120,
                MinHeight = 0,
                Height = EditorHeight,
                Padding = new Avalonia.Thickness(4, 0),
                VerticalAlignment = VerticalAlignment.Center,
                VerticalContentAlignment = VerticalAlignment.Center,
            };
            // 未編集なら(複数選択時に)空文字で上書きしないよう、編集有無を見て確定する。
            bool edited = false;
            tb.TextChanged += (_, _) => edited = true;
            tb.LostFocus += (_, _) =>
            {
                if (edited)
                {
                    h.SetString(tb.Text ?? string.Empty);
                }
            };
            // 外部変更の再読込。入力中(フォーカス保持)は触らない。プログラム的な Text 代入で
            // TextChanged → edited=true になるので、確定扱いにならないよう明示的に戻す。
            h.ExternalChanged += () =>
            {
                if (!tb.IsFocused)
                {
                    tb.Text = h.HasMultipleValues() ? string.Empty : h.GetString();
                    edited = false;
                }
            };
            return tb;
        }

        private static Control EnumEditor(PropertyHandle h)
        {
            bool multi = h.HasMultipleValues();
            var combo = new ComboBox
            {
                MinWidth = 120,
                MinHeight = 0,
                Height = EditorHeight,
                Padding = new Avalonia.Thickness(6, 0),
                PlaceholderText = multi ? MultiText : null,
                VerticalAlignment = VerticalAlignment.Center,
                VerticalContentAlignment = VerticalAlignment.Center,
            };
            ZnEnum? def = h.Desc.Type.EnumId is { } id ? h.Registry.FindEnum(id) : null;
            if (def != null)
            {
                var entries = def.Entries.ToList();
                combo.ItemsSource = entries.Select(e => e.EffectiveDisplayName).ToList();
                combo.SelectedIndex = multi ? -1 : entries.FindIndex(e => e.Value == h.GetEnum());
                combo.SelectionChanged += (_, _) =>
                {
                    int i = combo.SelectedIndex;
                    if (i >= 0 && i < entries.Count)
                    {
                        h.SetEnum(entries[i].Value);
                    }
                };
                // 外部変更の再読込。同値なら SelectionChanged → Set は no-op。選択操作中は触らない。
                h.ExternalChanged += () =>
                {
                    if (!combo.IsDropDownOpen)
                    {
                        combo.SelectedIndex = h.HasMultipleValues()
                            ? -1
                            : entries.FindIndex(e => e.Value == h.GetEnum());
                    }
                };
            }
            return combo;
        }

        // ===== struct 専用 =====

        /// <summary>Vector3: X/Y/Z を横並びの数値フィールド(スピナー無し・軸色ラベル)で。</summary>
        private static Control Vector3Editor(PropertyHandle h)
        {
            var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4 };
            foreach (PropertyHandle child in h.Children())
            {
                // 軸ラベルは表示名(C++ reflection の "_x" は "X" に整形)。AxisBrush も整形後で判定する。
                string axis = child.Desc.EffectiveDisplayName;
                var field = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2 };
                field.Children.Add(new TextBlock
                {
                    Text = axis,
                    Width = 12,
                    VerticalAlignment = VerticalAlignment.Center,
                    Foreground = AxisBrush(axis),
                });
                // 狭いので複数値は「—」表記。
                field.Children.Add(MakeNumber(child, isInt: false, width: 56, multiPlaceholder: "—"));
                panel.Children.Add(field);
                // 子は行として存在しない(インライン葉)ので、親への外部変更通知を子ハンドルへ転送する。
                h.ExternalChanged += child.NotifyExternalChanged;
            }
            return panel;
        }

        /// <summary>
        /// Quaternion: 内部は四元数(_x/_y/_z/_w)のまま、表示・編集は **ZXY 外部回転のオイラー角(度)**。
        /// 変換はランタイム(<c>Quaternion::ToEulerZXYEx/FromEulerZXYEx</c>)ミラーの Mathematics を使う
        /// (特異点=フリップは Ex 変種が処理)。編集中はパネルを作り直さないので表示角は安定(ドラッグで巻き上げ可)。
        /// </summary>
        private static Control QuaternionEditor(PropertyHandle h)
        {
            var children = h.Children().ToList();
            PropertyHandle? Comp(string n) => children.FirstOrDefault(
                c => string.Equals(c.Desc.Name.TrimStart('_'), n, StringComparison.OrdinalIgnoreCase));
            PropertyHandle? cx = Comp("x"), cy = Comp("y"), cz = Comp("z"), cw = Comp("w");
            if (cx is null || cy is null || cz is null || cw is null)
            {
                return Vector3Editor(h); // 想定外スキーマ(4成分でない)は生成分表示にフォールバック
            }

            const double R2D = 180.0 / Math.PI;
            const double D2R = Math.PI / 180.0;

            Mathematics.Vector3 euler = new Mathematics.Quaternion(
                (float)cx.GetDouble(), (float)cy.GetDouble(), (float)cz.GetDouble(), (float)cw.GetDouble()).ToEulerZXYEx();
            double[] deg = { euler.X * R2D, euler.Y * R2D, euler.Z * R2D };

            var boxes = new SpinBox[3];

            void WriteBack()
            {
                Mathematics.Quaternion q = Mathematics.Quaternion.FromEulerZXYEx(
                    (float)(boxes[0].Value * D2R), (float)(boxes[1].Value * D2R), (float)(boxes[2].Value * D2R));
                // 4成分をまとめて親(struct)ハンドルへ1 Set。内部はクォータニオンのまま。ライブ編集中は
                // ランタイム反映のみ(履歴は積まない)、確定時に1件だけ積まれる(下の BeginLiveEdit/EndLiveEdit)。
                var sv = new StructValue();
                sv.Fields[cx.Desc.Name] = new ScalarValue((double)q.X);
                sv.Fields[cy.Desc.Name] = new ScalarValue((double)q.Y);
                sv.Fields[cz.Desc.Name] = new ScalarValue((double)q.Z);
                sv.Fields[cw.Desc.Name] = new ScalarValue((double)q.W);
                h.Set(sv);
            }

            var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4 };
            string[] axes = { "X", "Y", "Z" };
            for (int i = 0; i < 3; i++)
            {
                var box = new SpinBox
                {
                    MinWidth = 56,
                    MinHeight = 0,
                    Height = EditorHeight,
                    Padding = new Avalonia.Thickness(4, 0),
                    FormatString = "0.###",
                    Increment = 0.5, // 度/px(回転のスクラブ速度)
                    Value = deg[i],
                    VerticalAlignment = VerticalAlignment.Center,
                    VerticalContentAlignment = VerticalAlignment.Center,
                };
                box.ValueChanged += _ => WriteBack();
                box.EditStarted += () => h.BeginLiveEdit();
                box.EditEnded += () => h.EndLiveEdit();
                boxes[i] = box;

                var field = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2 };
                field.Children.Add(new TextBlock
                {
                    Text = axes[i],
                    Width = 12,
                    VerticalAlignment = VerticalAlignment.Center,
                    Foreground = AxisBrush(axes[i]),
                });
                field.Children.Add(box);
                panel.Children.Add(field);
            }

            // 外部変更(ギズモ回転等)の再読込。オイラー表示は同一回転でも別表現があり得るため、
            // 表示中の角が同じ回転を指しているなら触らない(ドラッグで巻き上げた角を勝手に正規化しない)。
            h.ExternalChanged += () =>
            {
                foreach (SpinBox box in boxes)
                {
                    if (box.IsUserEditing)
                    {
                        return;
                    }
                }
                var now = new Mathematics.Quaternion(
                    (float)cx.GetDouble(), (float)cy.GetDouble(), (float)cz.GetDouble(), (float)cw.GetDouble());
                Mathematics.Quaternion shown = Mathematics.Quaternion.FromEulerZXYEx(
                    (float)(boxes[0].Value * D2R), (float)(boxes[1].Value * D2R), (float)(boxes[2].Value * D2R));
                float dot = now.X * shown.X + now.Y * shown.Y + now.Z * shown.Z + now.W * shown.W;
                if (Math.Abs(dot) > 0.99999)
                {
                    return; // q と -q は同一回転
                }
                Mathematics.Vector3 e = now.ToEulerZXYEx();
                boxes[0].Value = e.X * R2D;
                boxes[1].Value = e.Y * R2D;
                boxes[2].Value = e.Z * R2D;
            };
            return panel;
        }

        private static IBrush AxisBrush(string axis) => axis switch
        {
            "X" => new SolidColorBrush(Color.FromRgb(0xD8, 0x5A, 0x5A)),
            "Y" => new SolidColorBrush(Color.FromRgb(0x7D, 0xBE, 0x5A)),
            "Z" => new SolidColorBrush(Color.FromRgb(0x5A, 0x8C, 0xD8)),
            _ => Brushes.Gray,
        };

        /// <summary>Color: スウォッチ。クリックで R/G/B/A スライダのフライアウトを開く。</summary>
        private static Control ColorEditor(PropertyHandle h)
        {
            var swatch = new Border
            {
                Width = 44,
                Height = 16,
                CornerRadius = new Avalonia.CornerRadius(3),
                BorderThickness = new Avalonia.Thickness(1),
                BorderBrush = new SolidColorBrush(Color.FromRgb(0x55, 0x5B, 0x60)),
                Background = new SolidColorBrush(ReadColor(h)),
            };

            void Refresh() => ((SolidColorBrush)swatch.Background!).Color = ReadColor(h);

            var sliders = new StackPanel { Width = 180, Spacing = 4, Margin = new Avalonia.Thickness(8) };
            foreach (PropertyHandle child in h.Children())
            {
                var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
                row.Children.Add(new TextBlock
                {
                    Text = child.Desc.EffectiveDisplayName,
                    Width = 14,
                    VerticalAlignment = VerticalAlignment.Center,
                });
                var slider = new Slider
                {
                    Minimum = 0,
                    Maximum = 1,
                    Value = child.GetDouble(),
                    Width = 140,
                };
                slider.ValueChanged += (_, e) =>
                {
                    child.SetDouble(e.NewValue);
                    Refresh();
                };
                row.Children.Add(slider);
                sliders.Children.Add(row);
            }

            var flyout = new Flyout { Content = sliders };
            // 外部変更の再読込(スウォッチ + スライダ)。フライアウトで編集中は触らない。
            h.ExternalChanged += () =>
            {
                if (flyout.IsOpen)
                {
                    return;
                }
                Refresh();
                int i = 0;
                foreach (PropertyHandle child in h.Children())
                {
                    if (i < sliders.Children.Count
                        && ((StackPanel)sliders.Children[i]).Children[1] is Slider s)
                    {
                        s.Value = child.GetDouble();
                    }
                    i++;
                }
            };

            var button = new Button
            {
                Content = swatch,
                Padding = new Avalonia.Thickness(2),
                VerticalAlignment = VerticalAlignment.Center,
                Flyout = flyout,
            };
            return button;
        }

        /// <summary>LinearColor: スウォッチをクリックすると円形 ColorPicker のフライアウトを開く。</summary>
        private static Control LinearColorEditor(PropertyHandle h)
        {
            // 成分の照合は先頭アンダースコアを除いた大小文字非依存で行う。C++ reflection スキーマ由来の
            // LinearColor はフィールド名が _r/_g/_b/_a(小文字・下線付き)なので、"R"/"G"/"B"/"A" 直引きだと
            // 全て null になり、書き込み(→dirty)も初期読み取りも失われていた。
            var children = h.Children().ToList();
            static string Norm(string n) => n.TrimStart('_');
            PropertyHandle? Ch(string n) =>
                children.FirstOrDefault(c => string.Equals(Norm(c.Desc.Name), n, StringComparison.OrdinalIgnoreCase));
            float Read(string n, float def) => (float)(Ch(n)?.GetDouble() ?? def);

            var picker = new ColorPicker
            {
                Width = 440,
                Margin = new Avalonia.Thickness(8),
                Color = new LinearColor(Read("R", 0), Read("G", 0), Read("B", 0), Read("A", 1)),
            };
            picker.OldColor = picker.Color;

            var swatch = new Border
            {
                Width = 44,
                Height = 16,
                CornerRadius = new Avalonia.CornerRadius(3),
                BorderThickness = new Avalonia.Thickness(1),
                BorderBrush = new SolidColorBrush(Color.FromRgb(0x55, 0x5B, 0x60)),
                Background = new SolidColorBrush(ToSrgbColor(picker.Color)),
            };

            void WriteColor(LinearColor c)
            {
                ((SolidColorBrush)swatch.Background!).Color = ToSrgbColor(c);
                // 4成分をまとめて親(struct)ハンドルへ1 Set(ライブ編集中は反映のみ・履歴は積まない)。
                var sv = new StructValue();
                void Set(string n, float v)
                {
                    if (Ch(n) is { } ch)
                    {
                        sv.Fields[ch.Desc.Name] = new ScalarValue((double)v);
                    }
                }
                Set("R", c.R);
                Set("G", c.G);
                Set("B", c.B);
                Set("A", c.A);
                h.Set(sv);
            }

            picker.PropertyChanged += (_, e) =>
            {
                if (e.Property == ColorPicker.ColorProperty)
                {
                    WriteColor(picker.Color);
                }
            };

            // ピッカーは独立したモードレスウィンドウで開く(開いたままシーンや他プロパティも操作できる)。
            // 開→閉を1ジェスチャに: 開いている間はランタイムへライブ反映(履歴は積まない)、
            // 閉じたときに「開始前→確定色」の Undo を1件だけ積む。キャンセルは開始前の色へ戻してから閉じる。
            Window? window = null;

            void OpenPickerWindow(Control anchor)
            {
                if (window != null)
                {
                    window.Activate();
                    return;
                }
                // Old/New 比較(とキャンセルの戻し先)の基準は「このウィンドウを開いた時点の色」。
                picker.OldColor = picker.Color;

                var okButton = new Button { Content = "OK", MinWidth = 72, IsDefault = true };
                var cancelButton = new Button { Content = "キャンセル", MinWidth = 72, IsCancel = true };
                var buttons = new StackPanel
                {
                    Orientation = Avalonia.Layout.Orientation.Horizontal,
                    Spacing = 6,
                    HorizontalAlignment = HorizontalAlignment.Right,
                    Margin = new Avalonia.Thickness(8, 0, 8, 8),
                };
                buttons.Children.Add(okButton);
                buttons.Children.Add(cancelButton);
                var root = new StackPanel();
                root.Children.Add(picker);
                root.Children.Add(buttons);

                window = new Window
                {
                    Title = "カラーピッカー",
                    Content = root,
                    SizeToContent = SizeToContent.WidthAndHeight,
                    CanResize = false,
                    ShowInTaskbar = false,
                    WindowStartupLocation = WindowStartupLocation.CenterOwner,
                };
                bool cancelled = false;
                okButton.Click += (_, _) => window!.Close();
                cancelButton.Click += (_, _) => { cancelled = true; window!.Close(); };
                window.Closed += (_, _) =>
                {
                    // ピッカー本体は使い回すため、次回開くときに備えてツリーから切り離す。
                    root.Children.Remove(picker);
                    if (cancelled)
                    {
                        picker.Color = picker.OldColor; // → WriteColor 経由でランタイム側も戻る
                    }
                    h.EndLiveEdit();
                    window = null;
                };
                h.BeginLiveEdit();
                if (TopLevel.GetTopLevel(anchor) is Window owner)
                {
                    window.Show(owner);
                }
                else
                {
                    window.Show();
                }
            }

            // 外部変更の再読込。ピッカーで編集中は触らない。picker.Color 代入 → WriteColor は
            // 同値 Set(no-op)+スウォッチ更新に落ちるのでエコーしない。
            h.ExternalChanged += () =>
            {
                if (window == null)
                {
                    picker.Color = new LinearColor(Read("R", 0), Read("G", 0), Read("B", 0), Read("A", 1));
                    ((SolidColorBrush)swatch.Background!).Color = ToSrgbColor(picker.Color);
                }
            };

            var button = new Button
            {
                Content = swatch,
                Padding = new Avalonia.Thickness(2),
                VerticalAlignment = VerticalAlignment.Center,
            };
            button.Click += (_, _) => OpenPickerWindow(button);
            return button;
        }

        private static Color ToSrgbColor(LinearColor c) => Color.FromArgb(
            ColorMath.ToByte(c.A),
            ColorMath.ToByte(ColorMath.LinearToSrgb(c.R)),
            ColorMath.ToByte(ColorMath.LinearToSrgb(c.G)),
            ColorMath.ToByte(ColorMath.LinearToSrgb(c.B)));

        private static Color ReadColor(PropertyHandle h)
        {
            if (h.Get() is StructValue sv)
            {
                byte ToByte(string name, double fallback)
                {
                    double v = (sv.Field(name) as ScalarValue)?.AsDouble() ?? fallback;
                    return (byte)Math.Clamp(v * 255.0, 0, 255);
                }
                return Color.FromArgb(ToByte("A", 1.0), ToByte("R", 0), ToByte("G", 0), ToByte("B", 0));
            }
            return Colors.Black;
        }
    }
}
