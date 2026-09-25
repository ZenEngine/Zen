using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Controls;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;

namespace ZenEditor.CurveEditor.Embedded
{
    /// <summary>
    /// 埋め込みカーブ(RuntimeFloatCurve / RuntimeVectorCurve / RuntimeLinearColorCurve)の詳細パネル編集子を登録する。
    /// 1 行 = カーブ資産のピッカー(子プロパティ <c>asset</c> を組み込みの規則で)+ 形のプレビュー + 「Edit…」。
    /// 資産が設定されている間はランタイムが資産を評価するので、埋め込みキーの編集は無効にする。
    /// </summary>
    public sealed class RuntimeCurvePropertyEditorRegistration : IPropertyEditorRegistration
    {
        public void Register(IPropertyEditorRegistrar registrar)
        {
            foreach (string name in new[] { "RuntimeFloatCurve", "RuntimeVectorCurve", "RuntimeLinearColorCurve" })
            {
                registrar.RegisterStruct(name, h => RuntimeCurvePropertyEditor.Create(h, registrar));
            }
        }
    }

    public static class RuntimeCurvePropertyEditor
    {
        /// <summary>行の編集子。<paramref name="registry"/> は子の <c>asset</c> 欄(アセットピッカー)を作るのに使う。</summary>
        public static Control Create(PropertyHandle h, IPropertyEditorRegistry registry)
        {
            RuntimeCurveValue.TryGetKind(h.Desc.Type.StructId ?? default, out RuntimeCurveKind kind);
            PropertyHandle? assetHandle = h.Children().FirstOrDefault(c => c.Desc.Name == RuntimeCurveValue.AssetField);
            Control? assetEditor = assetHandle != null ? registry.Create(assetHandle) : null;

            var preview = new RuntimeCurvePreview { Width = 120, Height = 28, Kind = kind };
            var edit = new Button { Content = "Edit…", Padding = new Thickness(8, 2), VerticalAlignment = VerticalAlignment.Center };
            ToolTip.SetTip(edit, "Edit the embedded keys");
            var note = new TextBlock { Text = "Using asset", Opacity = 0.6, VerticalAlignment = VerticalAlignment.Center, FontSize = 11 };

            void Refresh()
            {
                var value = h.Get() as StructValue ?? new StructValue();
                bool usesAsset = RuntimeCurveValue.HasAsset(value);
                preview.Value = value;
                preview.Opacity = usesAsset ? 0.35 : 1;
                edit.IsEnabled = !usesAsset && !h.ReadOnly && !h.HasMultipleValues();
                note.IsVisible = usesAsset;
            }

            edit.Click += (_, _) => RuntimeCurveEditorWindow.Open(edit, h, kind);
            h.ExternalChanged += Refresh;
            h.Changed += Refresh;
            Refresh();

            var line = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
            var frame = new Border { Child = preview, BorderThickness = new Thickness(1) };
            frame.Bind(Border.BorderBrushProperty, frame.GetResourceObservable("ZenControlsBorderBrush"));
            line.Children.Add(frame);
            line.Children.Add(edit);
            line.Children.Add(note);
            var root = new StackPanel { Spacing = 4 };
            if (assetEditor != null) { root.Children.Add(assetEditor); }
            root.Children.Add(line);
            return root;
        }
    }

    /// <summary>埋め込みカーブの形を小さく描く(チャンネルごとの折れ線。全チャンネルの時間範囲・値域で正規化)。</summary>
    public sealed class RuntimeCurvePreview : Control
    {
        public static readonly StyledProperty<StructValue?> ValueProperty =
            AvaloniaProperty.Register<RuntimeCurvePreview, StructValue?>(nameof(Value));

        private static readonly IBrush[] Palette =
        {
            new SolidColorBrush(Color.FromRgb(0xE0, 0x6C, 0x6C)),
            new SolidColorBrush(Color.FromRgb(0x7C, 0xC4, 0x6C)),
            new SolidColorBrush(Color.FromRgb(0x6C, 0x9C, 0xE0)),
            new SolidColorBrush(Color.FromRgb(0xC8, 0xC8, 0xC8)),
        };

        static RuntimeCurvePreview()
        {
            AffectsRender<RuntimeCurvePreview>(ValueProperty);
        }

        public StructValue? Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public RuntimeCurveKind Kind { get; set; }

        public override void Render(DrawingContext context)
        {
            var bounds = new Rect(Bounds.Size);
            context.FillRectangle(Brushes.Transparent, bounds);
            if (Value is not { } value || bounds.Width < 4 || bounds.Height < 4) { return; }
            FloatCurve[] curves = RuntimeCurveValue.ReadChannels(value, Kind);
            List<CurveKey> all = curves.SelectMany(c => c.Keys).ToList();
            if (all.Count == 0) { return; }
            long t0 = all.Min(k => k.Tick), t1 = all.Max(k => k.Tick);
            if (t1 == t0) { t1 = t0 + 1; }
            const int samples = 48;
            var values = new float[curves.Length][];
            float vMin = float.MaxValue, vMax = float.MinValue;
            for (int c = 0; c < curves.Length; c++)
            {
                values[c] = new float[samples + 1];
                for (int i = 0; i <= samples; i++)
                {
                    float v = curves[c].Evaluate(t0 + (t1 - t0) * (double)i / samples);
                    values[c][i] = v;
                    vMin = Math.Min(vMin, v);
                    vMax = Math.Max(vMax, v);
                }
            }
            if (vMax - vMin < 1e-6f) { vMin -= 0.5f; vMax = vMin + 1; } // 平坦なカーブは中央の線
            double pad = 2;
            for (int c = 0; c < curves.Length; c++)
            {
                if (curves[c].Keys.Count == 0) { continue; }
                var geometry = new StreamGeometry();
                using (StreamGeometryContext g = geometry.Open())
                {
                    for (int i = 0; i <= samples; i++)
                    {
                        double x = pad + (bounds.Width - pad * 2) * i / samples;
                        double y = pad + (bounds.Height - pad * 2) * (1 - (values[c][i] - vMin) / (vMax - vMin));
                        if (i == 0) { g.BeginFigure(new Point(x, y), false); } else { g.LineTo(new Point(x, y)); }
                    }
                    g.EndFigure(false);
                }
                IBrush brush = curves.Length == 1 ? Palette[2] : Palette[c % Palette.Length];
                context.DrawGeometry(null, new Pen(brush, 1.25), geometry);
            }
        }
    }

    /// <summary>
    /// 埋め込みカーブの編集窓(モードレス)。開いてから閉じるまでを 1 回のライブ編集で括る = Undo 1 件。
    /// 変更のたびに値を書き戻す(= ライブ同期)。OK / 閉じる = 確定、キャンセル = 開く前の値へ戻す。
    /// </summary>
    public sealed class RuntimeCurveEditorWindow
    {
        private readonly PropertyHandle _handle;
        private readonly RuntimeCurveKind _kind;
        private readonly FloatCurve[] _channels;

        private RuntimeCurveEditorWindow(PropertyHandle handle, RuntimeCurveKind kind)
        {
            _handle = handle;
            _kind = kind;
            var value = handle.Get() as StructValue ?? new StructValue();
            _channels = RuntimeCurveValue.ReadChannels(value, kind);
            TimeRate rate = RuntimeCurveValue.ReadRate(value);
            Time = new TimeViewport { Rate = rate, DisplayMode = TimeDisplayMode.Seconds };
            State = new CurveEditorState(Time);
            IReadOnlyList<string> names = RuntimeCurveValue.ChannelNames(kind);
            for (int c = 0; c < _channels.Length; c++)
            {
                State.AddTrack(_channels[c], names[c], _channels.Length == 1 ? 4 : c);
                _channels[c].Changed += _ => Push();
            }
        }

        public TimeViewport Time { get; }
        public CurveEditorState State { get; }
        public IReadOnlyList<FloatCurve> Channels => _channels;

        /// <summary>編集モデルの現在値を書き戻す(ライブ編集のスコープ内 = Undo はまとめて 1 件)。</summary>
        public void Push()
        {
            var original = _handle.Get() as StructValue ?? new StructValue();
            _handle.Set(RuntimeCurveValue.Write(original, _kind, _channels));
        }

        /// <summary>窓を開く(テストは <see cref="CreateSession"/> で UI 無しに同じ流れを使う)。</summary>
        public static ZenDialogWindow Open(Control anchor, PropertyHandle handle, RuntimeCurveKind kind)
        {
            RuntimeCurveEditorWindow session = CreateSession(handle, kind);
            var dialog = new ZenDialogWindow { Title = $"Edit {handle.Desc.EffectiveDisplayName}", Width = 900, Height = 520 };
            dialog.SetBody(session.BuildBody());
            bool cancelled = false;
            dialog.AddButton("OK", ZenDialogButtonKind.Primary, () => dialog.Close());
            dialog.AddButton("キャンセル", ZenDialogButtonKind.Cancel, () => { cancelled = true; dialog.Close(); });
            dialog.Closed += (_, _) => session.End(cancelled);
            if (TopLevel.GetTopLevel(anchor) is Window owner) { dialog.Show(owner); } else { dialog.Show(); }
            return dialog;
        }

        /// <summary>編集の開始(ライブ編集を開く)。</summary>
        public static RuntimeCurveEditorWindow CreateSession(PropertyHandle handle, RuntimeCurveKind kind)
        {
            var session = new RuntimeCurveEditorWindow(handle, kind);
            handle.BeginLiveEdit();
            if (!session.State.FrameAll())
            {
                session.Time.SetRange(session.Time.Rate.SecondsToTicks(-0.05), session.Time.Rate.SecondsToTicks(1.05));
                session.State.Values.SetRange(-0.1, 1.1);
            }
            return session;
        }

        /// <summary>編集の終了。cancelled = 開く前の値へ戻す。</summary>
        public void End(bool cancelled)
        {
            if (cancelled) { _handle.CancelLiveEdit(); } else { _handle.EndLiveEdit(); }
        }

        private Control BuildBody()
        {
            var top = new WrapPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(8, 4) };
            top.Children.Add(new CurveKeyInspector { State = State, Margin = new Thickness(0, 0, 16, 2) });
            top.Children.Add(new CurveEditorToolbar { State = State, Margin = new Thickness(0, 0, 0, 2) });

            var channels = new StackPanel { Margin = new Thickness(8, 4), Spacing = 2, Width = 250 };
            IReadOnlyList<string> names = RuntimeCurveValue.ChannelNames(_kind);
            CurveExtrapolation[] choices = Enum.GetValues<CurveExtrapolation>();
            for (int c = 0; c < _channels.Length; c++)
            {
                int index = c;
                var row = new Grid { ColumnDefinitions = new ColumnDefinitions("*,90,90") };
                var visible = new CheckBox { Content = names[c], IsChecked = true };
                visible.IsCheckedChanged += (_, _) => State.SetTrackVisible(index, visible.IsChecked == true);
                var pre = new ComboBox { ItemsSource = choices, SelectedItem = _channels[c].PreExtrapolation, FontSize = 11, Margin = new Thickness(2, 0) };
                var post = new ComboBox { ItemsSource = choices, SelectedItem = _channels[c].PostExtrapolation, FontSize = 11, Margin = new Thickness(2, 0) };
                pre.SelectionChanged += (_, _) => { if (pre.SelectedItem is CurveExtrapolation e) { _channels[index].PreExtrapolation = e; } };
                post.SelectionChanged += (_, _) => { if (post.SelectedItem is CurveExtrapolation e) { _channels[index].PostExtrapolation = e; } };
                Grid.SetColumn(pre, 1);
                Grid.SetColumn(post, 2);
                row.Children.Add(visible);
                row.Children.Add(pre);
                row.Children.Add(post);
                channels.Children.Add(row);
            }

            // 単体のカーブ編集なので再生ヘッドは持たない(ルーラは時間目盛り+ズーム/スクロールだけ)。
            var ruler = new TimeRuler { Viewport = Time, Height = 24, IsPlayheadVisible = false, IsScrubEnabled = false };
            var view = new CurveEditorView { State = State, IsPlayheadVisible = false };

            var right = new DockPanel();
            DockPanel.SetDock(ruler, Dock.Top);
            right.Children.Add(ruler);
            right.Children.Add(view);

            var body = new DockPanel();
            DockPanel.SetDock(top, Dock.Top);
            DockPanel.SetDock(channels, Dock.Left);
            body.Children.Add(top);
            body.Children.Add(channels);
            body.Children.Add(right);
            view.SizeChanged += (_, e) =>
            {
                if (e.PreviousSize.Width <= 0 && e.NewSize.Width > 0) { State.FrameAll(); }
            };
            return body;
        }
    }
}
