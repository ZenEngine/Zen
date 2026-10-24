using System;
using System.Collections.Generic;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core;
using ZenEditor.UI;

namespace ZenEditor.App.ViewModels
{
    /// <summary>About タブの 1 行(キー / 値)。</summary>
    public sealed record AboutEntry(string Key, string Value);

    /// <summary>
    /// Help &gt; About Zen Editor。値は <see cref="EditorVersionInfo"/>(エディタ/ビルド環境)と
    /// <see cref="ZenProject"/>(開いているプロジェクト)から組む。Copy は Copy ボタン用のプレーンテキスト。
    /// </summary>
    public sealed partial class AboutViewModel : ObservableObject, IEditorTabDocument
    {
        private readonly ZenProject _project;
        private readonly IClipboardService? _clipboard;

        public AboutViewModel(ZenProject project, IClipboardService? clipboard)
        {
            _project = project;
            _clipboard = clipboard;
            VersionLine = $"Version {EditorVersionInfo.EditorVersion}  ({EditorVersionInfo.Configuration})";
            EditorEntries = new[]
            {
                new AboutEntry("Commit", EditorVersionInfo.Commit),
                new AboutEntry("Branch", EditorVersionInfo.Branch),
                new AboutEntry("Built", EditorVersionInfo.BuildTimestampUtc is { } t ? t.ToLocalTime().ToString("yyyy-MM-dd HH:mm") : "-"),
                new AboutEntry(".NET", EditorVersionInfo.DotNetVersion),
                new AboutEntry("Avalonia", EditorVersionInfo.AvaloniaVersion),
                new AboutEntry("OS", EditorVersionInfo.OsDescription),
                new AboutEntry("Editor dir", EditorVersionInfo.EditorDir),
            };
            ProjectEntries = new[]
            {
                new AboutEntry("Project", project.Name),
                new AboutEntry("Project file", string.IsNullOrEmpty(project.FilePath) ? "-" : project.FilePath),
                new AboutEntry("EngineVersion", string.IsNullOrEmpty(project.EngineVersion) ? "-" : project.EngineVersion),
                new AboutEntry("FileVersion", project.FileVersion.ToString()),
            };
        }

        public string TabTitle => "About Zen Editor";

        /// <summary>タブ窓側が差す「このタブを閉じる」。</summary>
        public Action? CloseTab { private get; set; }

        public string VersionLine { get; }

        public IReadOnlyList<AboutEntry> EditorEntries { get; }

        public IReadOnlyList<AboutEntry> ProjectEntries { get; }

        public bool CanCopy => _clipboard != null;

        [RelayCommand(CanExecute = nameof(CanCopy))]
        private void Copy()
        {
            if (_clipboard != null)
            {
                _ = _clipboard.SetTextAsync(EditorVersionInfo.FormatReport(_project));
            }
        }

        [RelayCommand]
        private void Close() => CloseTab?.Invoke();
    }
}
