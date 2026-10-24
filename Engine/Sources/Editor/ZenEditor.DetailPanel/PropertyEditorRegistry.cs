using System;
using System.Collections.Generic;
using System.Linq;
using System.Numerics;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Reflection;
using ZenEditor.UI;
using ZenEditor.Controls;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 基本型エディタ(bool/int/float/string/enum)+ struct 専用エディタ(Vector3/Color)。
    /// 複数選択で値が割れている場合はプレースホルダ(「複数の値」)や三状態で表す。
    /// 特定型に依存した編集子(アセット参照ピッカー等)は基盤に持たず、<see cref="RegisterEditor"/> で外から差す。
    /// </summary>
    internal sealed class PropertyEditorRegistry : IPropertyEditorRegistrar
    {
        // 行を詰めるためのコンパクトな編集子の高さ。
        /// <summary>行内編集子に付ける Classes。寸法は Themes/DetailEditors.axaml(単一の真実)。</summary>
        private const string EditorClass = "detail-editor";
        /// <summary>
        /// 行内編集子の共通固定幅(単一の真実)。スカラー数値(SpinBox)・カラーボタンはこの幅、
        /// VectorBox の各成分はこの 5/8(3 成分で 1.875 倍、4 成分で 2.5 倍)。変えるときはここだけ。
        /// </summary>
        private const double EditorWidth = 112;
        private const double VectorComponentWidth = EditorWidth * 5.0 / 8.0; // 70
        /// <summary>スカラー数値欄の幅上限(スライダ無しは EditorWidth 固定)。</summary>
        private const double ScalarMaxWidth = EditorWidth;
        /// <summary>スライダ範囲付きスカラー数値欄の幅上限(操作面として広め。列幅いっぱいにはしない)。</summary>
        private const double SliderMaxWidth = 220;
        private const string MultiText = "複数の値";

        private readonly Dictionary<TypeId, Func<PropertyHandle, Control>> _structEditors = new();

        // 型に依らないカスタム編集子(先勝ち)。DetailPanel は中身を知らず、ホストが登録する。
        private readonly List<Func<PropertyHandle, Control?>> _custom = new();

        // 画面スポイト(プラットフォーム実装。ヘッドレス/非 Windows では null = ボタン非表示)。
        private readonly IScreenColorProvider? _screenColor;

        public PropertyEditorRegistry(IScreenColorProvider? screenColor = null)
        {
            _screenColor = screenColor;
            // UE の IPropertyTypeCustomization 相当: struct id ごとに専用エディタを登録。
            RegisterStruct("Vector3", VectorEditor);
            RegisterStruct("Color", ColorEditor);
            // LinearColor は ColorPickerButton(円形 HSV の ColorView 窓。短縮名と FullName 両方で対応)。
            RegisterStruct("LinearColor", LinearColorEditor);
            RegisterStruct("ZenEditor.Mathematics.LinearColor", LinearColorEditor);
            // C++ reflection スキーマ由来の数学型(フィールドは _x/_y/_z[/_w])。Vector3Editor は
            // 子フィールド数に依存しないので 2〜4 成分どれにも使える(VectorBox)。
            RegisterStruct("Vector3f", VectorEditor);
            // 同じ理由で 2 成分(UI ウィジェットの preferredSize / renderPivot 等)にも使える。
            RegisterStruct("Vector2f", VectorEditor);
            // 4 成分(_x/_y/_z/_w)も同じ VectorBox で編集する。
            RegisterStruct("Vector4f", VectorEditor);
            // Quaternion は内部はクォータニオン(_x/_y/_z/_w)のまま、表示・編集は ZXY オイラー角(度)で行う。
            RegisterStruct("Quaternion", QuaternionEditor);
            // カラーグレーディングのホイール: 属性 ColorGradingMode の付いた 4 成分(Vector4f = r, g, b, master)。
            // C++ の ZNPROPERTY(ColorGradingMode = Gain) → SchemaDump "meta" → Property.Meta(Docs/Design/ColorGrading.md §6)。
            _custom.Add(h => h.Desc.GetMeta(ColorGradingModeMeta) is { } mode && h.Children().Count() == 4 ? ColorWheelEditor(h, mode) : null);
        }

        /// <summary>カラーグレーディングのホイールを出す属性(値 = Lift / Gamma / Gain / Offset)。</summary>
        public const string ColorGradingModeMeta = "ColorGradingMode";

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
                    TypeKind.Int or TypeKind.Float or TypeKind.Double => NumberEditor(handle),
                    TypeKind.String or TypeKind.Name => handle.Desc.GetMeta("FilePath") != null ? FilePathEditor(handle) : TextEditor(handle),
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
                Classes = { EditorClass },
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

            // Fluent CheckBox はプロパティでは綺麗に縮まないので、レイアウトごと縮小して行高に収める
            // (倍率はテーマ側 DetailCheckBoxScale)。
            return new LayoutTransformControl { Child = cb, Classes = { EditorClass } };
        }

        /// <summary>
        /// 数値行。型で欄を選ぶ: 小数 = <see cref="FloatBox"/>、UInt64 = <see cref="UnsignedIntegerBox"/>(上半分も正確に)、
        /// それ以外の整数 = <see cref="IntegerBox"/>(型の幅を hard の範囲にする)。整数は double を経由せずに読み書きする。
        /// </summary>
        private static Control MakeNumber(PropertyHandle h, double width, string multiPlaceholder)
        {
            ZnTypeRef type = h.Desc.Type;
            if (type.Kind != TypeKind.Int)
            {
                var floatBox = new FloatBox
                {
                    FormatString = FloatBox.DefaultFormat, // 1.0 / 2.3(末尾 0 省略・小数 1 桁は必ず出す)
                    Increment = 0.02, // 1px あたりの基準変化量(√|開始値| で自動スケール)
                    Step = 0.1,       // Up/Down 1 押下
                };
                return SetUpNumber(floatBox, h, width, multiPlaceholder, h.GetDouble, h.SetDouble, (meta, _) => meta, typeRange: null);
            }
            if (type.IntegerType == IntegerType.UInt64)
            {
                // UInt64 は long のビットパターンで持つ(PropertyValue の整数の表現)。
                return SetUpNumber(new UnsignedIntegerBox(), h, width, multiPlaceholder,
                    () => unchecked((ulong)h.GetInt()), v => h.SetInt(unchecked((long)v)), IntegerBound<ulong>, typeRange: null);
            }
            // 整数は型の幅(UInt8 なら 0..255)も hard の範囲(ランタイムは下位バイトだけ写すので、超えると黙って化ける)。
            (long, long)? range = type.TryGetIntegerRange(out long imin, out long imax) ? (imin, imax) : null;
            return SetUpNumber(new IntegerBox(), h, width, multiPlaceholder, h.GetInt, h.SetInt, IntegerBound<long>, range);
        }

        /// <summary>
        /// メタデータの範囲(double)を整数の境界にする。下限は切り上げ・上限は切り下げ(1.9 を下限にしたら 1 を許さない)。型の範囲で飽和。
        /// </summary>
        private static T IntegerBound<T>(double meta, bool isLower) where T : struct, INumber<T> =>
            T.CreateSaturating(isLower ? Math.Ceiling(meta) : Math.Floor(meta));

        /// <summary>
        /// 数値の欄を PropertyHandle へ結線する(型に依らない部分)。ValueChanged → Set、EditStarted/EditEnded → ライブ編集
        /// (1 ジェスチャ = Undo 1 件)、ExternalChanged → 編集中でなければ再読込(Value 代入はエコーしない)。
        /// <paramref name="fromMeta"/> = メタデータの範囲(double)を値の型へ直す(第 2 引数 = 下限か)。<paramref name="typeRange"/> = 型の幅(整数のみ)。
        /// </summary>
        private static TBox SetUpNumber<TBox, T>(TBox box, PropertyHandle h, double width, string multiPlaceholder,
            Func<T> read, Action<T> write, Func<double, bool, T> fromMeta, (T Min, T Max)? typeRange)
            where TBox : NumericBox<T>
            where T : struct, INumber<T>
        {
            bool multi = h.HasMultipleValues();
            box.MinWidth = width; // 幅は呼び出し側の文脈(単独 EditorWidth / ベクトル成分 VectorComponentWidth)。高さはテーマ
            box.Classes.Add(EditorClass);
            box.Value = read();
            box.PlaceholderText = multiPlaceholder;
            box.IsValueUnset = multi;
            box.VerticalAlignment = VerticalAlignment.Center;
            // 範囲は 2 段(UE と同じ): ClampMin/Max = hard(入力も超えられない)、UIMin/Max = soft(スクラブが止まる
            // だけで、入力/ステップでは超えられる)。UI* しか無ければ soft のみ。
            if (h.Desc.TryGetMetaFloat("ClampMin", out double cmin))
            {
                box.Minimum = fromMeta(cmin, true);
            }
            if (h.Desc.TryGetMetaFloat("ClampMax", out double cmax))
            {
                box.Maximum = fromMeta(cmax, false);
            }
            // 型の幅だけで両端が決まったときはスライダにしない(Int32 で幅 40 億のスライダになる)。
            if (typeRange is { } tr)
            {
                bool rangeFromMeta = box.HasSliderRange;
                box.Minimum = box.Minimum is { } lo ? T.Max(lo, tr.Min) : tr.Min;
                box.Maximum = box.Maximum is { } hi ? T.Min(hi, tr.Max) : tr.Max;
                if (!rangeFromMeta)
                {
                    box.IsSliderFillEnabled = false;
                }
            }
            if (h.Desc.TryGetMetaFloat("UIMin", out double umin))
            {
                box.SoftMinimum = fromMeta(umin, true);
            }
            if (h.Desc.TryGetMetaFloat("UIMax", out double umax))
            {
                box.SoftMaximum = fromMeta(umax, false);
            }
            // 幅は UE の詳細パネルと同じく列幅いっぱいにはしない: 左寄せで上限を持つ(桁数に依らず読みやすい幅)。
            // スライダ範囲(UIMin/UIMax か Clamp 両方)があれば「箱幅 = 範囲全体」の操作面として少し広く取る。
            box.HorizontalAlignment = HorizontalAlignment.Left;
            box.MaxWidth = box.HasSliderRange ? SliderMaxWidth : ScalarMaxWidth;
            box.ValueChanged += (_, e) => write(e.NewValue);
            // 1ジェスチャ(スクラブ/編集/キー)= ライブ編集。ドラッグ中もランタイムへ反映する。
            // 変更をスコープ内へ即時記録し、確定時(EditEnded)に「開始前→確定値」の1件へまとめる。
            box.EditStarted += (_, _) => h.BeginLiveEdit();
            box.EditEnded += (_, _) => h.EndLiveEdit();
            // 外部変更の再読込。Value 代入は ValueChanged を発火しない(エコーなし)。編集/スクラブ中は触らない。
            h.ExternalChanged += () =>
            {
                if (!box.IsUserEditing)
                {
                    bool m = h.HasMultipleValues();
                    box.IsValueUnset = m;
                    if (!m)
                    {
                        box.Value = read();
                    }
                }
            };
            return box;
        }

        private static Control NumberEditor(PropertyHandle h) =>
            MakeNumber(h, width: EditorWidth, multiPlaceholder: MultiText);

        /// <summary>
        /// パス編集子([FilePath] メタ): テキスト欄 + 「…」ボタン。ボタンは OS のファイル/フォルダ選択
        /// (Avalonia StorageProvider)を開き、選んだローカルパスを値に書く。テキスト欄は通常の文字列編集。
        /// </summary>
        private static Control FilePathEditor(PropertyHandle h)
        {
            bool folder = string.Equals(h.Desc.GetMeta("FilePath"), "Folder", StringComparison.Ordinal);
            string? filter = h.Desc.GetMeta("FilePathFilter");
            string title = h.Desc.GetMeta("FilePathTitle") ?? h.Desc.EffectiveDisplayName;

            var text = (TextBox)TextEditor(h);
            text.Watermark ??= folder ? "フォルダを選択…" : "ファイルを選択…";
            var browse = new Button
            {
                Content = "…",
                Classes = { "arraybtn" },
                MinWidth = 26,
                Margin = new Thickness(4, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            ToolTip.SetTip(browse, folder ? "フォルダを選ぶ" : "ファイルを選ぶ");
            browse.Click += async (_, _) =>
            {
                if (TopLevel.GetTopLevel(browse)?.StorageProvider is not { } storage)
                {
                    return;
                }
                string? picked = null;
                if (folder)
                {
                    IReadOnlyList<IStorageFolder> folders = await storage.OpenFolderPickerAsync(new FolderPickerOpenOptions
                    {
                        Title = title,
                        AllowMultiple = false,
                    });
                    picked = folders.Count > 0 ? folders[0].TryGetLocalPath() : null;
                }
                else
                {
                    var options = new FilePickerOpenOptions { Title = title, AllowMultiple = false };
                    if (!string.IsNullOrEmpty(filter))
                    {
                        string[] patterns = filter.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
                            .Select(ext => "*." + ext.TrimStart('.')).ToArray();
                        options.FileTypeFilter = new[] { new FilePickerFileType(filter) { Patterns = patterns } };
                    }
                    IReadOnlyList<IStorageFile> files = await storage.OpenFilePickerAsync(options);
                    picked = files.Count > 0 ? files[0].TryGetLocalPath() : null;
                }
                if (!string.IsNullOrEmpty(picked))
                {
                    h.SetString(picked);
                    text.Text = picked;
                }
            };
            var root = new DockPanel { LastChildFill = true };
            DockPanel.SetDock(browse, Dock.Right);
            root.Children.Add(browse);
            root.Children.Add(text);
            return root;
        }

        private static Control TextEditor(PropertyHandle h)
        {
            bool multi = h.HasMultipleValues();
            var tb = new TextBox
            {
                Text = multi ? string.Empty : h.GetString(),
                Watermark = multi ? MultiText : null,
                Classes = { EditorClass },
            };
            // 未編集なら(複数選択時に)空文字で上書きしないよう、編集有無を見て確定する。
            bool edited = false;
            tb.TextChanged += (_, _) => edited = true;
            void Commit()
            {
                if (edited)
                {
                    edited = false; // 確定済み = 続く LostFocus で二重に書かない(Undo が 1 件で済む)
                    h.SetString(tb.Text ?? string.Empty);
                }
            }
            // 確定 = Enter / フォーカスが外れたとき(DCC ツールと同じ)。Esc = 入力を捨てて今の値へ戻す。
            // トンネルで受ける(TextBox 自身や親のキー割り当てより先。Enter が既定ボタン等へ流れない)。
            tb.AddHandler(InputElement.KeyDownEvent, (_, e) =>
            {
                if (tb.AcceptsReturn || e.KeyModifiers != KeyModifiers.None)
                {
                    return;
                }
                if (e.Key == Key.Enter)
                {
                    Commit();
                    e.Handled = true;
                }
                else if (e.Key == Key.Escape && edited)
                {
                    tb.Text = h.HasMultipleValues() ? string.Empty : h.GetString();
                    edited = false;
                    e.Handled = true;
                }
            }, RoutingStrategies.Tunnel);
            tb.LostFocus += (_, _) => Commit();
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
                PlaceholderText = multi ? MultiText : null,
                Classes = { EditorClass },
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

        /// <summary>
        /// 2〜4 成分の数値 struct(Vector2f/Vector3/Vector3f 等)= <see cref="VectorBox"/>。
        /// 各成分は子ハンドルへ直接書き、ライブ編集も成分単位(その成分の子ハンドル)で括る。
        /// 子は行として存在しない(インライン葉)ので、親の外部変更通知でここから成分を再読込する。
        /// </summary>
        private static Control VectorEditor(PropertyHandle h)
        {
            var children = h.Children().ToList();
            if (children.Count < 2 || children.Count > 4)
            {
                // 想定外の成分数は素の数値行を横に並べる(壊さない)。
                var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4 };
                foreach (PropertyHandle child in children)
                {
                    panel.Children.Add(MakeNumber(child, width: VectorComponentWidth, multiPlaceholder: "—"));
                    h.ExternalChanged += child.NotifyExternalChanged;
                }
                return panel;
            }

            var box = new VectorBox
            {
                Dimension = children.Count,
                // 軸ラベルは表示名(C++ reflection の "_x" は "X" に整形)。
                Labels = children.Select(c => c.Desc.EffectiveDisplayName).ToList(),
                ComponentWidth = VectorComponentWidth,
                HorizontalAlignment = HorizontalAlignment.Left, // 詳細パネルでは幅いっぱいに伸ばさず成分幅×次元で固定
                Increment = 0.05,
                Step = 0.1,
                PlaceholderText = "—", // 狭いので複数値は「—」表記
            };
            void Reload()
            {
                int mask = 0;
                for (int i = 0; i < children.Count; i++)
                {
                    if (children[i].HasMultipleValues())
                    {
                        mask |= 1 << i;
                    }
                    else
                    {
                        box.SetComponent(i, children[i].GetDouble());
                    }
                }
                box.UnsetMask = mask;
            }
            Reload();
            box.ComponentChanged += (_, e) => children[e.Index].SetDouble(e.NewValue);
            box.EditStarted += (_, e) => children[e.Index].BeginLiveEdit();
            box.EditEnded += (_, e) => children[e.Index].EndLiveEdit();
            h.ExternalChanged += () =>
            {
                if (!box.IsEditing)
                {
                    Reload();
                }
            };
            return box;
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
                return VectorEditor(h); // 想定外スキーマ(4成分でない)は生成分表示にフォールバック
            }

            const double R2D = 180.0 / Math.PI;
            const double D2R = Math.PI / 180.0;

            Mathematics.Vector3 euler = new Mathematics.Quaternion(
                (float)cx.GetDouble(), (float)cy.GetDouble(), (float)cz.GetDouble(), (float)cw.GetDouble()).ToEulerZXYEx();

            var box = new VectorBox
            {
                Dimension = 3,
                ComponentWidth = VectorComponentWidth,
                HorizontalAlignment = HorizontalAlignment.Left, // 詳細パネルでは幅いっぱいに伸ばさず成分幅×次元で固定
                Increment = 0.5, // 度/px(回転のスクラブ速度)
                Step = 1,
                X = euler.X * R2D,
                Y = euler.Y * R2D,
                Z = euler.Z * R2D,
            };

            Mathematics.Quaternion Shown() => Mathematics.Quaternion.FromEulerZXYEx(
                (float)(box.X * D2R), (float)(box.Y * D2R), (float)(box.Z * D2R));

            void WriteBack()
            {
                Mathematics.Quaternion q = Shown();
                // 4成分をまとめて親(struct)ハンドルへ1 Set。内部はクォータニオンのまま。ライブ編集中は
                // ランタイムへ即時反映し、変更はスコープ内に記録する。確定時に1件へまとまる。
                var sv = new StructValue();
                sv.Fields[cx.Desc.Name] = new ScalarValue((double)q.X);
                sv.Fields[cy.Desc.Name] = new ScalarValue((double)q.Y);
                sv.Fields[cz.Desc.Name] = new ScalarValue((double)q.Z);
                sv.Fields[cw.Desc.Name] = new ScalarValue((double)q.W);
                h.Set(sv);
            }

            box.ComponentChanged += (_, _) => WriteBack();
            box.EditStarted += (_, _) => h.BeginLiveEdit();
            box.EditEnded += (_, _) => h.EndLiveEdit();

            // 外部変更(ギズモ回転等)の再読込。オイラー表示は同一回転でも別表現があり得るため、
            // 表示中の角が同じ回転を指しているなら触らない(ドラッグで巻き上げた角を勝手に正規化しない)。
            h.ExternalChanged += () =>
            {
                if (box.IsEditing)
                {
                    return;
                }
                var now = new Mathematics.Quaternion(
                    (float)cx.GetDouble(), (float)cy.GetDouble(), (float)cz.GetDouble(), (float)cw.GetDouble());
                Mathematics.Quaternion shown = Shown();
                float dot = now.X * shown.X + now.Y * shown.Y + now.Z * shown.Z + now.W * shown.W;
                if (Math.Abs(dot) > 0.99999)
                {
                    return; // q と -q は同一回転
                }
                Mathematics.Vector3 e = now.ToEulerZXYEx();
                box.X = e.X * R2D;
                box.Y = e.Y * R2D;
                box.Z = e.Z * R2D;
            };
            return box;
        }

        /// <summary>色スウォッチの幅(単独 float の数値行と揃える)。</summary>
        private const double SwatchWidth = EditorWidth; // カラーボタン = SpinBox と同じ幅

        /// <summary>
        /// Color(sRGB の float 0-1 × R/G/B/A): <see cref="ColorPickerButton"/>。ピッカーは線形 <see cref="RgbaF"/> で
        /// 動くので、ここで sRGB ⇄ 線形を変換する(LinearColor と同じ結線・変換だけが違う)。
        /// </summary>
        private Control ColorEditor(PropertyHandle h) =>
            ColorStructEditor(h,
                toLinear: c => new RgbaF(ColorMath.SrgbToLinear(c.R), ColorMath.SrgbToLinear(c.G), ColorMath.SrgbToLinear(c.B), c.A),
                fromLinear: c => new RgbaF(ColorMath.LinearToSrgb(c.R), ColorMath.LinearToSrgb(c.G), ColorMath.LinearToSrgb(c.B), c.A));

        /// <summary>
        /// カラーグレーディングのホイール(属性 ColorGradingMode の付いた 4 成分 = r, g, b, master。子は宣言順に読む)。
        /// 円の中の点 = rgb の偏り(色相と大きさ。<see cref="ColorWheelMapping"/>)、下の欄 = 明るさ(master)と R / G / B の数値。
        /// 点のダブルクリックで rgb を中立へ戻す(明るさはそのまま)。中立は mode = Gain だけ 1(掛け算)、他は 0。
        /// ドラッグ・数値のスクラブは 1 ジェスチャ = Undo 1 件(Begin/EndLiveEdit)。4 成分はまとめて 1 回の Set で書く。
        /// </summary>
        private Control ColorWheelEditor(PropertyHandle h, string mode)
        {
            // 4 成分は宣言順(Vector4f = _x/_y/_z/_w)を r / g / b / master として読む(名前に依らない)。
            var children = h.Children().ToList();
            var byRole = new Dictionary<string, PropertyHandle>(StringComparer.Ordinal)
            {
                ["r"] = children[0],
                ["g"] = children[1],
                ["b"] = children[2],
                ["master"] = children[3],
            };
            PropertyHandle? Ch(string n) => byRole.TryGetValue(n, out PropertyHandle? child) ? child : null;
            bool multiplicative = string.Equals(mode, "Gain", StringComparison.Ordinal);
            double neutral = multiplicative ? 1.0 : 0.0;
            double range = multiplicative ? 0.5 : 0.25; // 半径 1 の点 = 偏りの幅(最大 − 最小)
            double Read(string n) => Ch(n)?.GetDouble() ?? neutral;

            var wheel = new HsvWheel { Width = 96, Height = 96, HorizontalAlignment = HorizontalAlignment.Left };
            FloatBox MakeBox(string tip, double increment)
            {
                var box = new FloatBox
                {
                    Classes = { EditorClass },
                    Increment = increment,
                    Step = increment * 5,
                    FormatString = FloatBox.DefaultFormat,
                    MinWidth = VectorComponentWidth * 0.75,
                    MaxWidth = VectorComponentWidth,
                    VerticalAlignment = VerticalAlignment.Center,
                };
                ToolTip.SetTip(box, tip);
                return box;
            }
            FloatBox master = MakeBox("明るさ(master)", 0.005);
            FloatBox red = MakeBox("R", 0.005);
            FloatBox green = MakeBox("G", 0.005);
            FloatBox blue = MakeBox("B", 0.005);
            bool syncing = false;

            void Write(double r, double g, double b, double m)
            {
                var sv = new StructValue();
                void Set(string n, double v)
                {
                    if (Ch(n) is { } ch)
                    {
                        sv.Fields[ch.Desc.Name] = new ScalarValue(v);
                    }
                }
                Set("r", r);
                Set("g", g);
                Set("b", b);
                Set("master", m);
                h.Set(sv);
            }
            void Show()
            {
                syncing = true;
                (double hue, double radius) = ColorWheelMapping.ToWheel(Read("r"), Read("g"), Read("b"), neutral, range);
                wheel.Hue = hue;
                wheel.Saturation = radius;
                master.Value = Read("master");
                red.Value = Read("r");
                green.Value = Read("g");
                blue.Value = Read("b");
                syncing = false;
            }
            Show();

            bool dragging = false;
            wheel.AddHandler(InputElement.PointerPressedEvent, (_, e) =>
            {
                if (e.ClickCount >= 2)
                {
                    // ダブルクリック = rgb を中立へ(点は中心へ)。ホイール自身の「押した位置へ点を動かす」は止める。
                    (double r, double g, double b) = ColorWheelMapping.Reset(neutral);
                    Write(r, g, b, Read("master"));
                    Show();
                    e.Handled = true;
                    return;
                }
                // ホイールが押した位置へ点を動かす(OnPointerPressed)より前に始める = ドラッグ全体が Undo 1 件。
                dragging = true;
                h.BeginLiveEdit();
            }, RoutingStrategies.Tunnel);
            // ドラッグの終わり: 離した・キャプチャを失った(別の窓へ奪われた等)・パネルから外された。どれでも 1 回だけ閉じる
            // (閉じないと Undo の記録が開いたままになり、その履歴の Undo / Redo ができなくなる)。
            void EndDrag()
            {
                if (dragging)
                {
                    dragging = false;
                    h.EndLiveEdit();
                }
            }
            wheel.AddHandler(InputElement.PointerReleasedEvent, (_, _) => EndDrag(), RoutingStrategies.Bubble, handledEventsToo: true);
            wheel.AddHandler(InputElement.PointerCaptureLostEvent, (_, _) => EndDrag(), RoutingStrategies.Direct | RoutingStrategies.Bubble,
                handledEventsToo: true);
            wheel.DetachedFromVisualTree += (_, _) => EndDrag();
            wheel.PropertyChanged += (_, e) =>
            {
                if (syncing || (e.Property != HsvWheel.HueProperty && e.Property != HsvWheel.SaturationProperty))
                {
                    return;
                }
                (double r, double g, double b) = ColorWheelMapping.FromWheel(wheel.Hue, wheel.Saturation, Read("r"), Read("g"), Read("b"),
                    neutral, range);
                Write(r, g, b, Read("master"));
                syncing = true;
                red.Value = r;
                green.Value = g;
                blue.Value = b;
                syncing = false;
            };

            void WireBox(FloatBox box)
            {
                box.ValueChanged += (_, _) =>
                {
                    if (syncing)
                    {
                        return;
                    }
                    Write(red.Value, green.Value, blue.Value, master.Value);
                    syncing = true;
                    (double hue, double radius) = ColorWheelMapping.ToWheel(red.Value, green.Value, blue.Value, neutral, range);
                    wheel.Hue = hue;
                    wheel.Saturation = radius;
                    syncing = false;
                };
                box.EditStarted += (_, _) => h.BeginLiveEdit();
                box.EditEnded += (_, _) => h.EndLiveEdit();
            }
            WireBox(master);
            WireBox(red);
            WireBox(green);
            WireBox(blue);

            h.ExternalChanged += () =>
            {
                if (dragging || master.IsUserEditing || red.IsUserEditing || green.IsUserEditing || blue.IsUserEditing)
                {
                    return;
                }
                Show();
            };

            var fields = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2 };
            void Labeled(string label, FloatBox box)
            {
                fields.Children.Add(new TextBlock { Text = label, Opacity = 0.6, VerticalAlignment = VerticalAlignment.Center });
                fields.Children.Add(box);
            }
            Labeled("Y", master);
            Labeled("R", red);
            Labeled("G", green);
            Labeled("B", blue);
            var panel = new StackPanel { Orientation = Orientation.Vertical, Spacing = 4 };
            panel.Children.Add(wheel);
            panel.Children.Add(fields);
            return panel;
        }

        /// <summary>
        /// LinearColor: スウォッチのボタン(<see cref="ColorPickerButton"/>)。クリックでモードレスのピッカー窓が開く。
        /// meta <c>HDR</c> があれば横に強さの欄を出し、値を「0..1 の色 × 強さ」として編集する(ピッカーは 0..1 の色だけを扱うため。
        /// 1 を超える成分があれば最大の成分を強さとして見せる)。
        /// 開→閉を 1 ジェスチャに: 開いている間はライブ反映とスコープ内の変更記録を行い、閉じたときに
        /// 「開始前→確定色」の Undo を 1 件だけ積む。キャンセルはボタン側が開始前の色へ戻してから閉じる。
        /// ウィジェット側の色型は <see cref="RgbaF"/>(Zen 非依存)で、LinearColor との対応はここで取る。
        /// </summary>
        private Control LinearColorEditor(PropertyHandle h) =>
            ColorStructEditor(h, toLinear: c => c, fromLinear: c => c);

        /// <summary>
        /// R/G/B/A の float struct を <see cref="ColorPickerButton"/> で編集する共通結線。
        /// <paramref name="toLinear"/>/<paramref name="fromLinear"/> は struct の値空間とピッカー(線形)の間の変換。
        /// 開→閉を 1 ジェスチャに: 開いている間はライブ反映とスコープ内の変更記録を行い、閉じたときに
        /// 「開始前→確定色」の Undo を 1 件だけ積む。キャンセルはボタン側が開始前の色へ戻してから閉じる。
        /// </summary>
        private Control ColorStructEditor(PropertyHandle h, Func<RgbaF, RgbaF> toLinear, Func<RgbaF, RgbaF> fromLinear)
        {
            // 成分の照合は先頭アンダースコアを除いた大小文字非依存で行う(C++ reflection 由来は _r/_g/_b/_a)。
            var children = h.Children().ToList();
            static string Norm(string n) => n.TrimStart('_');
            PropertyHandle? Ch(string n) =>
                children.FirstOrDefault(c => string.Equals(Norm(c.Desc.Name), n, StringComparison.OrdinalIgnoreCase));
            float Read(string n, float def) => (float)(Ch(n)?.GetDouble() ?? def);
            RgbaF ReadRgba() => toLinear(new RgbaF(Read("R", 0), Read("G", 0), Read("B", 0), Read("A", 1)));

            // RGB / RGBA の切替: A 成分が無い struct、または meta NoAlpha(例: ライト色など α に意味が無い欄)は RGB のみ。
            bool hasAlpha = Ch("A") != null && h.Desc.GetMeta("NoAlpha") == null;
            // HDR(meta HDR): 値 = 0..1 の色 × 強さ。1 以下の色は強さ 1 のまま見せる。
            bool hdr = h.Desc.GetMeta("HDR") != null;
            (RgbaF Color, double Intensity) Split(RgbaF c)
            {
                float peak = Math.Max(c.R, Math.Max(c.G, c.B));
                return !hdr || peak <= 1f ? (c, 1.0) : (new RgbaF(c.R / peak, c.G / peak, c.B / peak, c.A), peak);
            }
            (RgbaF initialColor, double initialIntensity) = Split(ReadRgba());
            var button = new ColorPickerButton
            {
                Width = SwatchWidth,
                Classes = { EditorClass },
                Color = initialColor,
                IsAlphaEnabled = hasAlpha,
                ScreenColorProvider = _screenColor,
            };
            FloatBox? intensityBox = hdr
                ? new FloatBox
                {
                    Classes = { EditorClass },
                    Value = initialIntensity,
                    Minimum = 0,
                    Increment = 0.02,
                    Step = 0.1,
                    FormatString = FloatBox.DefaultFormat,
                    MinWidth = VectorComponentWidth,
                    MaxWidth = ScalarMaxWidth,
                    VerticalAlignment = VerticalAlignment.Center,
                }
                : null;

            void WriteColor(RgbaF picked)
            {
                double intensity = intensityBox?.Value ?? 1.0;
                var linear = new RgbaF(
                    (float)(picked.R * intensity), (float)(picked.G * intensity), (float)(picked.B * intensity), picked.A);
                RgbaF c = fromLinear(linear);
                // 4成分をまとめて親(struct)ハンドルへ1 Set(ライブ編集中はスコープ内へ記録)。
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
                if (hasAlpha)
                {
                    Set("A", c.A); // RGB のみのときは A を触らない(既存値を保つ)
                }
                h.Set(sv);
            }

            button.PropertyChanged += (_, e) =>
            {
                if (e.Property == ColorPickerButton.ColorProperty)
                {
                    WriteColor(button.Color);
                }
            };
            button.EditStarted += h.BeginLiveEdit;
            button.EditEnded += _ => h.EndLiveEdit(); // キャンセル時はボタンが Color を戻し済み → WriteColor でランタイムも戻る

            // 外部変更の再読込。ピッカー / 強さを編集中は触らない。強さを先に入れてから色を入れる
            // (色の代入は WriteColor を呼ぶが、そのときの強さが新しい値なら書く値は同じ = no-op でエコーしない)。
            h.ExternalChanged += () =>
            {
                if (button.IsEditing || intensityBox is { IsUserEditing: true })
                {
                    return;
                }
                (RgbaF color, double intensity) = Split(ReadRgba());
                if (intensityBox != null)
                {
                    intensityBox.Value = intensity;
                }
                button.Color = color;
            };
            if (intensityBox == null)
            {
                return button;
            }
            intensityBox.ValueChanged += (_, _) => WriteColor(button.Color);
            intensityBox.EditStarted += (_, _) => h.BeginLiveEdit();
            intensityBox.EditEnded += (_, _) => h.EndLiveEdit();
            ToolTip.SetTip(intensityBox, "Intensity (the value is color × intensity)");
            var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4, VerticalAlignment = VerticalAlignment.Center };
            row.Children.Add(button);
            row.Children.Add(new TextBlock { Text = "×", Opacity = 0.6, VerticalAlignment = VerticalAlignment.Center });
            row.Children.Add(intensityBox);
            return row;
        }
    }
}
