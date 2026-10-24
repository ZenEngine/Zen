using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Headless;
using Avalonia.Controls;
using Avalonia.VisualTree;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using System.Linq;
using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.UITests
{
    /// <summary>
    /// FloatBox(lookless 数値入力)の振る舞い。値/表示の分離・キーボードステップ・クランプ・
    /// 編集セッション(EditStarted/EditEnded)・:invalid 擬似クラスを、ヘッドレス窓に載せて検証する。
    /// </summary>
    public sealed class NumericBoxTests
    {
        private static (Window Window, TBox Box) Mount<TBox>(TBox box) where TBox : NumericBoxBase
        {
            var window = new Window { Content = box, Width = 200, Height = 60 };
            window.Show();
            window.UpdateLayout(); // ヘッドレスでもヒットテスト用に Bounds を確定させる(ポインタ注入テスト)
            return (window, box);
        }

        [AvaloniaFact]
        public void DefaultTheme_AppliesHeadless_AndBindsText()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 1.5 });
            var textBox = box.FindDescendantOfType<TextBox>();

            Assert.NotNull(textBox); // テンプレートは自前ロード(ホストのリソース登録不要)
            Assert.Equal("1.5", textBox!.Text);
            Assert.True(textBox.IsReadOnly); // 表示モード
        }

        [AvaloniaFact]
        public void StepBy_UpDown_WithModifiers()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 10, Step = 1 });
            var changes = new List<(double Old, double New)>();
            box.ValueChanged += (_, e) => changes.Add((e.OldValue, e.NewValue));

            box.StepBy(+1);
            Assert.Equal(11, box.Value);
            box.StepBy(-1);
            Assert.Equal(10, box.Value);
            box.StepBy(+1, KeyModifiers.Shift);
            Assert.Equal(20, box.Value); // ×10
            box.StepBy(-1, KeyModifiers.Control);
            Assert.Equal(19.9, box.Value, 6); // ×0.1

            Assert.Equal(4, changes.Count);
            Assert.Equal((10, 11), changes[0]);
        }

        [AvaloniaFact]
        public void StepBy_TargetIsDecidedBeforeEditStarted()
        {
            // EditStarted のハンドラが Step を変えても、その押下の行き先は押した時点の Step で決まる。
            (_, FloatBox box) = Mount(new FloatBox { Value = 10, Step = 1 });
            var changes = new List<(double Old, double New)>();
            box.ValueChanged += (_, e) => changes.Add((e.OldValue, e.NewValue));
            box.EditStarted += (_, _) => box.Step = 10;

            box.StepBy(+1);
            Assert.Equal(11, box.Value);
            Assert.Equal((10, 11), changes.Single());
        }

        [AvaloniaFact]
        public void StepBy_ClampsToMinMax_AndRoundsInteger()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 9, Step = 5, Minimum = 0, Maximum = 10 });
            box.StepBy(+1);
            Assert.Equal(10, box.Value);
            box.StepBy(-1);
            box.StepBy(-1);
            box.StepBy(-1);
            Assert.Equal(0, box.Value);

            (_, IntegerBox intBox) = Mount(new IntegerBox { Value = 3, Step = 1 });
            intBox.StepBy(+1, KeyModifiers.Control);
            Assert.Equal(4, intBox.Value); // 整数は Ctrl ×0.1 でも最小 1 ステップ
            Assert.Equal("4", intBox.Text);
        }

        [AvaloniaFact]
        public void Edit_EnterCommits_EvaluatesExpression_AndBracketsSession()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 2 });
            int started = 0, ended = 0;
            box.EditStarted += (_, _) => started++;
            box.EditEnded += (_, _) => ended++;

            box.BeginEdit();
            Assert.True(box.IsEditing);
            Assert.Contains(":editing", box.Classes);
            Assert.Equal(1, started);

            box.Text = "(2+3)*4";
            box.CommitEdit();

            Assert.False(box.IsEditing);
            Assert.Equal(20, box.Value);
            Assert.Equal("20.0", box.Text); // 既定書式は小数 1 桁を必ず出す(1.0 / 2.3)
            Assert.Equal(1, ended);
        }

        [AvaloniaFact]
        public void Edit_EscCancels_RestoresText_NoValueChanged()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 7 });
            int changed = 0;
            box.ValueChanged += (_, _) => changed++;

            box.BeginEdit();
            box.Text = "123";
            box.CancelEdit();

            Assert.Equal(7, box.Value);
            Assert.Equal("7.0", box.Text);
            Assert.Equal(0, changed);
            Assert.DoesNotContain(":editing", box.Classes);
        }

        [AvaloniaFact]
        public void Edit_InvalidText_SetsInvalidPseudoClass_UntilFixed()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 1 });
            box.BeginEdit();

            box.Text = "abc";
            Assert.Contains(":invalid", box.Classes);

            box.Text = "42";
            Assert.DoesNotContain(":invalid", box.Classes);

            box.Text = "1/";
            box.CommitEdit(); // 評価不能な確定は元の値へ戻す
            Assert.Equal(1, box.Value);
            Assert.DoesNotContain(":invalid", box.Classes);
        }

        [AvaloniaFact]
        public void ProgrammaticValue_DoesNotEcho_ValueChanged_AndUnsetShowsPlaceholder()
        {
            (_, FloatBox box) = Mount(new FloatBox { Value = 1, PlaceholderText = "複数の値" });
            int changed = 0;
            box.ValueChanged += (_, _) => changed++;

            box.Value = 5;
            Assert.Equal("5.0", box.Text);
            Assert.Equal(0, changed);

            box.IsValueUnset = true;
            Assert.Equal(string.Empty, box.Text);
            Assert.Contains(":unset", box.Classes);

            box.StepBy(+1); // ユーザー確定で未確定状態は解ける
            Assert.False(box.IsValueUnset);
            Assert.Equal(1, changed);
        }

        // ===== スクラブ(ヘッドレスのポインタ注入) =====

        // 窓(高さ 60)の中で箱は縦中央(y≈19..41)に置かれるので y=30 を叩く。
        // ヘッドレスは 2 つ目の窓へポインタを配らないことがあるので、1 テスト 1 窓で中身だけ差し替える。
        private static TBox Remount<TBox>(Window window, TBox box) where TBox : NumericBoxBase
        {
            window.Content = box;
            window.UpdateLayout();
            return box;
        }

        private static void Scrub(Window window, double fromX, double toX, RawInputModifiers modifiers = RawInputModifiers.None)
        {
            var from = new Point(fromX, 30);
            window.MouseMove(from, modifiers); // ヘッドレスはポインタ位置を先に知らせないと差し替え後の要素へ配らない
            window.MouseDown(from, MouseButton.Left, modifiers);
            window.MouseMove(new Point(fromX + 5, 30), modifiers); // 4px 閾値を超えてスクラブ開始(この時点が起点)
            window.MouseMove(new Point(toX, 30), modifiers);
            window.MouseUp(new Point(toX, 30), MouseButton.Left, modifiers);
        }

        /// <summary>1px = Increment × max(1, √|開始値|)。開始値 0 なら素の Increment、100 なら 10 倍。</summary>
        [AvaloniaFact]
        public void Scrub_SensitivityScalesWithStartValue()
        {
            (Window w1, FloatBox box) = Mount(new FloatBox { Value = 0, Increment = 0.02 });
            int started = 0, ended = 0;
            box.EditStarted += (_, _) => started++;
            box.EditEnded += (_, _) => ended++;
            Scrub(w1, 10, 65); // 起点 15 → 65 = 50px
            Assert.Equal(1.0, box.Value, 6);
            Assert.Equal(1, started);
            Assert.Equal(1, ended);
            Assert.False(box.IsEditing); // ドラッグして離しても編集モードには入らない

            FloatBox big = Remount(w1, new FloatBox { Value = 100, Increment = 0.02 });
            Scrub(w1, 10, 65);
            Assert.Equal(110.0, big.Value, 6); // √100 = 10 倍
        }

        [AvaloniaFact]
        public void Scrub_ShiftIsCoarse_CtrlIsFine_IntegerCtrlSnapsToStep()
        {
            (Window w1, FloatBox shift) = Mount(new FloatBox { Value = 0, Increment = 0.02 });
            Scrub(w1, 10, 65, RawInputModifiers.Shift);
            Assert.Equal(10.0, shift.Value, 6); // ×10

            FloatBox ctrl = Remount(w1, new FloatBox { Value = 0, Increment = 0.02 });
            Scrub(w1, 10, 65, RawInputModifiers.Control);
            Assert.Equal(0.1, ctrl.Value, 6); // ×0.1

            IntegerBox intBox = Remount(w1, new IntegerBox { Value = 0, Increment = 0.25, Step = 5 });
            Scrub(w1, 10, 65, RawInputModifiers.Control); // 50px × 0.25 × 0.1 = 1.25 → Step=5 の倍数へ吸着 → 0
            Assert.Equal(0, intBox.Value);
            Scrub(w1, 10, 165, RawInputModifiers.Control); // 150px → 3.75 → 5
            Assert.Equal(5, intBox.Value);
        }

        /// <summary>整数の Ctrl の吸着は、変位の小数を残したまま最も近い Step の倍数へ(先に整数へ丸めて境界の手前で次の倍数へ行かない)。</summary>
        [AvaloniaFact]
        public void IntegerBox_CtrlSnapKeepsTheFractionUntilTheStepBoundary()
        {
            (Window w1, IntegerBox box) = Mount(new IntegerBox { Value = 0, Increment = 1, Step = 10 });
            Scrub(w1, 10, 61, RawInputModifiers.Control); // 46px × 1 × 0.1 = 4.6 → 最も近い 10 の倍数は 0
            Assert.Equal(0, box.Value);
            IntegerBox right = Remount(w1, new IntegerBox { Value = 0, Increment = 1, Step = 10 });
            Scrub(w1, 10, 66, RawInputModifiers.Control); // 51px → 5.1 → 10
            Assert.Equal(10, right.Value);

            // 真ん中ちょうどは倍数の番号が偶数の側(開始値の商が奇数でも、最終の番号で決める)。
            // 開始値 9(感度 = Increment × √9 = 1)+ 120px × 0.1 = 12 → 21 = 6 × 3.5 → 番号 4(偶数)= 24。
            IntegerBox tie = Remount(w1, new IntegerBox { Value = 9, Increment = 1.0 / 3.0, Step = 6 });
            Scrub(w1, 10, 135, RawInputModifiers.Control);
            Assert.Equal(24, tie.Value);

            // Step が ulong の最大でも、double を経由せずに最も近い倍数(ulong の最大)へ。
            const ulong start = 9223372036854775809;
            UnsignedIntegerBox huge = Remount(w1, new UnsignedIntegerBox
            {
                Value = start, Step = ulong.MaxValue, Increment = 1.0 / Math.Sqrt(start),
            });
            Scrub(w1, 10, 25, RawInputModifiers.Control); // 10px × 0.1 ≈ 1
            Assert.Equal(ulong.MaxValue, huge.Value);
        }

        /// <summary>途方もない変位でも、型の端で止まる(Int128 の足し算が先に溢れて反対の端へ折り返さない)。</summary>
        [AvaloniaFact]
        public void IntegerBox_HugeScrubSaturatesInsteadOfWrapping()
        {
            (Window w1, IntegerBox box) = Mount(new IntegerBox { Value = 1, Increment = 1e40 });
            Scrub(w1, 10, 25);
            Assert.Equal(long.MaxValue, box.Value);
            UnsignedIntegerBox unsigned = Remount(w1, new UnsignedIntegerBox { Value = 1, Increment = 1e40 });
            Scrub(w1, 10, 25);
            Assert.Equal(ulong.MaxValue, unsigned.Value);
            IntegerBox negative = Remount(w1, new IntegerBox { Value = -1, Increment = 1e40 });
            Scrub(w1, 60, 20); // 左へ
            Assert.Equal(long.MinValue, negative.Value);
        }

        /// <summary>整数のステップは double を経由しない(2^53 + 1 の Step・long の端)。Ctrl ×0.1 は偶数丸め。</summary>
        [AvaloniaFact]
        public void IntegerBox_StepsStayExact()
        {
            (Window w1, IntegerBox big) = Mount(new IntegerBox { Value = 0, Step = 9007199254740993 });
            big.StepBy(+1);
            Assert.Equal(9007199254740993, big.Value);
            IntegerBox edge = Remount(w1, new IntegerBox { Value = long.MinValue, Step = long.MaxValue });
            edge.StepBy(+1);
            Assert.Equal(-1, edge.Value);
            IntegerBox tie = Remount(w1, new IntegerBox { Value = 0, Step = 25 });
            tie.StepBy(+1, KeyModifiers.Control); // 2.5 → 2(偶数丸め)
            Assert.Equal(2, tie.Value);
            IntegerBox up = Remount(w1, new IntegerBox { Value = 0, Step = 35 });
            up.StepBy(+1, KeyModifiers.Control); // 3.5 → 4
            Assert.Equal(4, up.Value);
        }

        /// <summary>スライダ範囲 = soft が両方 → それ、無ければ hard が両方 → それ、どちらも無ければ無し。</summary>
        [AvaloniaFact]
        public void SliderRange_FromSoftOrHard_ExposesFraction()
        {
            var soft = new FloatBox { Value = 2.5, SoftMinimum = 0, SoftMaximum = 10, Minimum = -100, Maximum = 100 };
            Assert.True(soft.HasSliderRange);
            Assert.Equal(0.25, soft.SliderFraction, 6);
            Assert.Contains(":slider", soft.Classes);

            var hard = new FloatBox { Value = 50, Minimum = 0, Maximum = 200 };
            Assert.True(hard.HasSliderRange);
            Assert.Equal(0.25, hard.SliderFraction, 6);

            var none = new FloatBox { Value = 3, SoftMaximum = 10, Maximum = 100 }; // 片側だけでは範囲にならない
            Assert.False(none.HasSliderRange);
            Assert.Equal(0.0, none.SliderFraction);
            Assert.DoesNotContain(":slider", none.Classes);

            hard.Value = 500; // 範囲外はクランプした割合
            Assert.Equal(1.0, hard.SliderFraction);
        }

        /// <summary>スライダ表示中のドラッグは「箱の幅 = 範囲全体」の写像(開始値に依らない・√スケール無し)。</summary>
        [AvaloniaFact]
        public void SliderMode_DragMapsWidthToRange()
        {
            (Window w, FloatBox box) = Mount(new FloatBox { Value = 0, Minimum = 0, Maximum = 100, Increment = 0.02 });
            Scrub(w, 10, 65); // 起点 15 → 65 = 50px / 幅 200 → 範囲 100 の 1/4 = 25
            Assert.Equal(25.0, box.Value, 0.5);

            FloatBox fromTwenty = Remount(w, new FloatBox { Value = 20, Minimum = 0, Maximum = 100, Increment = 0.02 });
            Scrub(w, 10, 65);
            Assert.Equal(45.0, fromTwenty.Value, 0.5); // 開始値が大きくても速度は変わらない

            FloatBox shift = Remount(w, new FloatBox { Value = 0, Minimum = 0, Maximum = 100 });
            Scrub(w, 10, 65, RawInputModifiers.Shift); // ×10 = 250 → 範囲でクランプ
            Assert.Equal(100.0, shift.Value, 0.5);
        }

        /// <summary>塗り(PART_Fill)の幅 = SliderFraction × TextBox の内側幅(外周から FillInset ずつ除く)。</summary>
        [AvaloniaFact]
        public void SliderFill_WidthFollowsFraction()
        {
            (Window w, FloatBox box) = Mount(new FloatBox { Value = 25, Minimum = 0, Maximum = 100 });
            Border fill = box.GetVisualDescendants().OfType<Border>().First(b => b.Name == "PART_Fill");
            TextBox textBox = box.FindDescendantOfType<TextBox>()!;
            w.UpdateLayout();
            double inset = NumericBoxBase.FillInset;

            Assert.True(fill.IsVisible);
            Assert.Equal(0.25 * (textBox.Bounds.Width - inset * 2), fill.Width, 1.0);

            box.Value = 75;
            w.UpdateLayout();
            Assert.Equal(0.75 * (textBox.Bounds.Width - inset * 2), fill.Width, 1.0);
        }

        /// <summary>
        /// 塗りは枠に接しない: 外周から FillInset(枠 1px + 下地の隙間)だけ内側に置き、上下にも同じ隙間を残す
        /// (隙間に下地が見えて、枠と塗りの境界がはっきりする)。
        /// </summary>
        [AvaloniaFact]
        public void SliderFill_InsetLeavesGapInsideBorder()
        {
            (Window w, FloatBox box) = Mount(new FloatBox { Value = 100, Minimum = 0, Maximum = 100 });
            Border fill = box.GetVisualDescendants().OfType<Border>().First(b => b.Name == "PART_Fill");
            TextBox textBox = box.FindDescendantOfType<TextBox>()!;
            w.UpdateLayout();
            double inset = NumericBoxBase.FillInset;

            Assert.True(inset >= 2.0); // 枠 1px の内側に最低 1px の隙間
            Assert.Equal(inset, Canvas.GetLeft(fill));
            Assert.Equal(inset, Canvas.GetTop(fill));
            Assert.Equal(textBox.Bounds.Height - inset * 2, fill.Height, 0.5);
            // 満杯(fraction=1)でも右端に隙間が残る。
            Assert.Equal(textBox.Bounds.Width - inset * 2, fill.Width, 0.5);
        }

        /// <summary>IsSliderFillEnabled=false は塗りもスライダ写像も無効(隣に帯がある ColorView の行など)。</summary>
        [AvaloniaFact]
        public void IsSliderFillEnabled_False_HidesFill()
        {
            (Window w, FloatBox box) = Mount(new FloatBox { Value = 25, Minimum = 0, Maximum = 100, IsSliderFillEnabled = false, Increment = 0.02 });
            Border fill = box.GetVisualDescendants().OfType<Border>().First(b => b.Name == "PART_Fill");

            Assert.False(box.HasSliderRange);
            Assert.False(fill.IsVisible);
            Assert.DoesNotContain(":slider", box.Classes);

            Scrub(w, 10, 65); // 通常の Increment × √|開始値| の写像: 50px × 0.02 × √25 = 5
            Assert.Equal(30.0, box.Value, 6);
        }

        [AvaloniaFact]
        public void SoftRange_StopsScrub_ButNotTypedInput()
        {
            (Window w, FloatBox box) = Mount(new FloatBox { Value = 0, Increment = 1, SoftMaximum = 10, Maximum = 100 });
            Scrub(w, 10, 100); // 85px × 1 = 85 だが soft で 10 に止まる
            Assert.Equal(10, box.Value);

            box.BeginEdit();
            box.Text = "50";
            box.CommitEdit(); // 入力は soft を超えられる(hard 100 まで)
            Assert.Equal(50, box.Value);

            box.BeginEdit();
            box.Text = "500";
            box.CommitEdit();
            Assert.Equal(100, box.Value); // hard で止まる
        }

        [AvaloniaFact]
        public void Wheel_StepsOnlyWhenFocusedOrCtrl_OneGesturePerNotch()
        {
            (Window w, FloatBox box) = Mount(new FloatBox { Value = 5, Step = 1 });
            int started = 0, ended = 0;
            box.EditStarted += (_, _) => started++;
            box.EditEnded += (_, _) => ended++;

            w.MouseWheel(new Point(20, 30), new Vector(0, 1)); // 非フォーカス・修飾なし → 無視(パネルのスクロールを奪わない)
            Assert.Equal(5, box.Value);

            w.MouseWheel(new Point(20, 30), new Vector(0, 1), RawInputModifiers.Control); // Ctrl+ホイール = 細かいステップ
            Assert.Equal(5.1, box.Value, 6);
            Assert.Equal(1, started);
            Assert.Equal(1, ended);

            box.Focus();
            w.MouseWheel(new Point(20, 30), new Vector(0, 1)); // フォーカス中は素のステップ
            Assert.Equal(6.1, box.Value, 6);
            Assert.Equal(2, ended);
        }

        [AvaloniaFact]
        public void AxisBrush_TogglesAxisPart()
        {
            (_, FloatBox box) = Mount(new FloatBox());
            Assert.False(box.HasAxis);
            box.AxisBrush = Avalonia.Media.Brushes.Red;
            Assert.True(box.HasAxis);
        }

        /// <summary>
        /// 表示モードでは内側(Fluent TextBox が IBeam を当てる ScrollContentPresenter)まで左右矢印カーソル =
        /// 「ドラッグできる」と分かる。編集モードに入ると IBeam へ戻る。
        /// </summary>
        [AvaloniaFact]
        public void DisplayMode_InnerCursorIsScrubArrow_EditMode_IsIBeam()
        {
            (Window window, FloatBox box) = Mount(new FloatBox { Value = 1 });
            var presenter = box.GetVisualDescendants().OfType<Avalonia.Controls.Presenters.ScrollContentPresenter>().First();

            Assert.Equal("SizeWestEast", presenter.Cursor?.ToString());

            box.BeginEdit();
            Assert.Equal("Ibeam", presenter.Cursor?.ToString());

            box.CancelEdit();
            Assert.Equal("SizeWestEast", presenter.Cursor?.ToString());
            window.Close();
        }
    }
}
