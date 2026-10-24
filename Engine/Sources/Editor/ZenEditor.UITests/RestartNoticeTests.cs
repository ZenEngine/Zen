using System;
using System.Collections.Generic;
using System.ComponentModel;
using Avalonia.Headless.XUnit;
using CommunityToolkit.Mvvm.ComponentModel;
using Xunit;
using ZenEditor.App.ViewModels;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 設定画面の「要再起動」バー: <c>[RequiresRestart]</c> の設定を変えたときだけ出て、ランタイムだけで足りるなら
    /// その場で再起動できる。エディタごと必要な変更はボタンを出さない(押しても直らないため)。
    /// </summary>
    public partial class RestartNoticeTests
    {
        [SettingsFile(SettingsFileType.PerUser)]
        private sealed partial class Sample : ObservableObject, ISettingsUIProvider
        {
            public string SettingsTitle => "Sample";
            public int SettingsOrder => 0;

            [RequiresRestart(RestartScope.Runtime)]
            [ObservableProperty] public partial string Arguments { get; set; } = string.Empty;

            [RequiresRestart(RestartScope.RuntimeAndEditor)]
            [ObservableProperty] public partial bool Experimental { get; set; }

            [ObservableProperty] public partial double FieldOfView { get; set; } = 90.0;
        }

        /// <summary>保存先を持たない最小の IConfigService(値はインスタンスに載るだけ)。</summary>
        private sealed class MemoryConfig : IConfigService
        {
            private readonly Dictionary<Type, object> _instances = new();

            public T Load<T>() where T : new() => (T)Get(typeof(T));

            public void Save<T>(T instance) where T : new() { }

            public ConfigEditSession Open<T>() where T : new() => Open(typeof(T));

            public ConfigEditSession Open(Type type)
            {
                object instance = Get(type);
                return new ConfigEditSession(
                    ConfigReflector.BuildSchema(type), instance, new NativeTarget(instance), () => { });
            }

            private object Get(Type type)
            {
                if (!_instances.TryGetValue(type, out object? instance))
                {
                    instance = Activator.CreateInstance(type)!;
                    _instances[type] = instance;
                }
                return instance;
            }
        }

        private static (SettingsWindowViewModel Vm, Sample Settings, int[] Restarts) NewWindow()
        {
            var config = new MemoryConfig();
            int[] restarts = [0, 0]; // [0] = ランタイム / [1] = エディタ
            var vm = new SettingsWindowViewModel([typeof(Sample)], config, undo: null, clipboard: null,
                editors: new PropertyEditorRegistry(),
                restartRuntime: () => restarts[0]++, restartEditor: () => restarts[1]++);
            return (vm, config.Load<Sample>(), restarts);
        }

        /// <summary>エディタ設定とゲーム設定は別のウィンドウ = 見出しとタブ名が置き場を示す(既定はエディタ設定)。</summary>
        [AvaloniaFact]
        public void WindowTitle_NamesTheScope()
        {
            (SettingsWindowViewModel editor, _, _) = NewWindow();
            Assert.Equal("Editor Preferences", editor.WindowTitle);
            Assert.Equal("Editor Preferences", editor.TabTitle);

            var game = new SettingsWindowViewModel([typeof(Sample)], new MemoryConfig(), undo: null, clipboard: null,
                editors: new PropertyEditorRegistry(), windowTitle: "Project Settings");
            Assert.Equal("Project Settings", game.TabTitle);
        }

        [AvaloniaFact]
        public void BarStaysHiddenUntilARestartScopedSettingChanges()
        {
            (SettingsWindowViewModel vm, Sample settings, _) = NewWindow();
            Assert.False(vm.HasRestartNotice);

            settings.FieldOfView = 60.0; // 即座に効く設定 = バーは出ない
            Assert.False(vm.HasRestartNotice);

            settings.Arguments = "--attachPIX";
            Assert.True(vm.HasRestartNotice);
            Assert.True(vm.CanRestartRuntime);
            Assert.Contains("ランタイム", vm.RestartNotice);
        }

        [AvaloniaFact]
        public void RestartingClearsTheNotice_AndCallsTheHost()
        {
            (SettingsWindowViewModel vm, Sample settings, int[] restarts) = NewWindow();
            settings.Arguments = "--attachPIX";

            vm.RestartRuntimeCommand.Execute(null);

            Assert.Equal(1, restarts[0]);
            Assert.False(vm.HasRestartNotice); // 反映済み
            Assert.False(vm.CanRestartRuntime);
        }

        [AvaloniaFact]
        public void EditorScopedChanges_OfferTheEditorRestart_NotTheRuntimeOne()
        {
            (SettingsWindowViewModel vm, Sample settings, int[] restarts) = NewWindow();

            settings.Experimental = true;
            Assert.True(vm.HasRestartNotice);
            Assert.True(vm.CanRestartEditor);
            Assert.False(vm.CanRestartRuntime); // ランタイムだけ再起動しても直らない = そのボタンは出さない
            Assert.Contains("エディタ", vm.RestartNotice);

            // ランタイム範囲の変更が混ざっても、必要なのはエディタごとの再起動(強い方)のまま。
            settings.Arguments = "--attachPIX";
            Assert.True(vm.CanRestartEditor);
            Assert.False(vm.CanRestartRuntime);

            vm.RestartEditorCommand.Execute(null);
            Assert.Equal(1, restarts[1]);
            Assert.Equal(0, restarts[0]);
            // 実際に上がり直るかは終了の確認しだい(ここでは依頼まで)。案内は消さない。
            Assert.True(vm.HasRestartNotice);
        }

        [AvaloniaFact]
        public void WithoutAHost_TheButtonIsNotOffered()
        {
            var config = new MemoryConfig();
            var vm = new SettingsWindowViewModel([typeof(Sample)], config, undo: null, clipboard: null,
                editors: new PropertyEditorRegistry());

            config.Load<Sample>().Arguments = "--attachPIX";

            Assert.True(vm.HasRestartNotice); // 案内は出す
            Assert.False(vm.CanRestartRuntime); // 再起動の手段が無いので押させない
            Assert.False(vm.CanRestartEditor);
        }
    }
}
