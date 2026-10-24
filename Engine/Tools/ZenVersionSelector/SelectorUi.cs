namespace ZenVersionSelector
{
    /// <summary>
    /// 失敗の表示と一覧からの選択。<c>--no-ui</c> のときは窓を出さず、失敗は stderr、選択は「選べない」として扱う
    /// (スクリプト・テストで窓に止められない)。
    /// </summary>
    internal sealed class SelectorUi
    {
        private const string Caption = "Zen Version Selector";

        public SelectorUi(bool noUi)
        {
            NoUi = noUi;
            if (!noUi)
            {
                Application.EnableVisualStyles();
                Application.SetHighDpiMode(HighDpiMode.PerMonitorV2);
            }
        }

        public bool NoUi { get; }

        public void ShowError(string message)
        {
            Console.Error.WriteLine(message);
            if (!NoUi)
            {
                MessageBox.Show(message, Caption, MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        public void ShowInfo(string message)
        {
            Console.Out.WriteLine(message);
            if (!NoUi)
            {
                MessageBox.Show(message, Caption, MessageBoxButtons.OK, MessageBoxIcon.Information);
            }
        }

        /// <summary>一覧から 1 つ選ばせる。取り消し(または --no-ui)なら null。</summary>
        public int? Choose(string prompt, IReadOnlyList<string> items)
        {
            if (NoUi || items.Count == 0)
            {
                return null;
            }
            using var form = new Form
            {
                Text = Caption,
                StartPosition = FormStartPosition.CenterScreen,
                FormBorderStyle = FormBorderStyle.FixedDialog,
                MinimizeBox = false,
                MaximizeBox = false,
                AutoScaleMode = AutoScaleMode.Dpi,
                ClientSize = new Size(640, 300),
            };
            var label = new Label { Text = prompt, Dock = DockStyle.Top, AutoSize = false, Height = 48, Padding = new Padding(8) };
            var list = new ListBox { Dock = DockStyle.Fill, IntegralHeight = false };
            list.Items.AddRange(items.Cast<object>().ToArray());
            list.SelectedIndex = 0;
            var ok = new Button { Text = "OK", DialogResult = DialogResult.OK, Width = 96 };
            var cancel = new Button { Text = "Cancel", DialogResult = DialogResult.Cancel, Width = 96 };
            var buttons = new FlowLayoutPanel { Dock = DockStyle.Bottom, FlowDirection = FlowDirection.RightToLeft, Height = 44, Padding = new Padding(6) };
            buttons.Controls.Add(cancel);
            buttons.Controls.Add(ok);
            list.DoubleClick += (_, _) => { form.DialogResult = DialogResult.OK; form.Close(); };
            form.Controls.Add(list);
            form.Controls.Add(label);
            form.Controls.Add(buttons);
            form.AcceptButton = ok;
            form.CancelButton = cancel;
            return form.ShowDialog() == DialogResult.OK && list.SelectedIndex >= 0 ? list.SelectedIndex : null;
        }
    }
}
