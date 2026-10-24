using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.App.ViewModels;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ネスト式表示モードメニューの状態規約: 葉の選択で親グループにも●(IsChecked)が立ち、
    /// 別枝を選ぶと消える。表示ラベルは「グループ › 葉」。apply は選択時のみ(外部同期では呼ばない)。
    /// </summary>
    public sealed class ViewModeMenuViewModelTests
    {
        private static ViewModeMenuViewModel Make(List<int> applied, bool includePathTracer = true) =>
            new(ViewModeMenuViewModel.BuildSceneModes(includePathTracer), applied.Add);

        private static ViewModeNode Find(ViewModeMenuViewModel menu, string name) =>
            Flatten(menu.Roots).First(n => n.Name == name);

        private static IEnumerable<ViewModeNode> Flatten(IEnumerable<ViewModeNode> nodes) =>
            nodes.SelectMany(n => new[] { n }.Concat(Flatten(n.Children)));

        [Fact]
        public void SelectingNestedLeafChecksParentGroup()
        {
            List<int> applied = new();
            ViewModeMenuViewModel menu = Make(applied);

            menu.SelectCommand.Execute(Find(menu, "Pipeline Attribution"));

            Assert.Equal(16, menu.Current);
            Assert.Equal(new[] { 16 }, applied);
            Assert.True(Find(menu, "Pipeline Attribution").IsChecked);
            Assert.True(Find(menu, "MPH").IsChecked);          // 親の●
            Assert.False(Find(menu, "Meshlet").IsChecked);     // 兄弟は非選択
            Assert.False(Find(menu, "Lit").IsChecked);
            Assert.Equal("MPH › Pipeline Attribution", menu.CurrentLabel);
        }

        [Fact]
        public void SelectingTopLevelClearsGroupCheck()
        {
            List<int> applied = new();
            ViewModeMenuViewModel menu = Make(applied);
            menu.SelectCommand.Execute(Find(menu, "Meshlet"));
            Assert.True(Find(menu, "MPH").IsChecked);

            menu.SelectCommand.Execute(Find(menu, "Lit"));

            Assert.False(Find(menu, "MPH").IsChecked);
            Assert.False(Find(menu, "Meshlet").IsChecked);
            Assert.True(Find(menu, "Lit").IsChecked);
            Assert.Equal("Lit", menu.CurrentLabel);
            Assert.Equal(new[] { 15, 0 }, applied);
        }

        [Fact]
        public void GroupHeaderIsNotSelectableAndSetCurrentDoesNotApply()
        {
            List<int> applied = new();
            ViewModeMenuViewModel menu = Make(applied);

            menu.SelectCommand.Execute(Find(menu, "MPH")); // グループ見出し = 何も起きない
            Assert.Empty(applied);
            Assert.Equal(0, menu.Current);

            menu.SetCurrent(14); // 外部同期(所有側の真実)= apply しない
            Assert.Empty(applied);
            Assert.True(Find(menu, "Hi-Z").IsChecked);
            Assert.True(Find(menu, "MPH").IsChecked);
            Assert.Equal("MPH › Hi-Z", menu.CurrentLabel);
        }

        [Fact]
        public void PathTracerSentinelOnlyOnMainViewport()
        {
            Assert.Contains(Flatten(Make(new(), includePathTracer: true).Roots), n => n.Value == -1);
            Assert.DoesNotContain(Flatten(Make(new(), includePathTracer: false).Roots), n => n.Value == -1);
        }
    }
}
