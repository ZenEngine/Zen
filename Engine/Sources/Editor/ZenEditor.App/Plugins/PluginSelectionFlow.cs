using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Media;
using ZenEditor.Controls;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Plugins;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// プロジェクトを開くときのプラグインの確認(Docs/Design/Plugins.md §3)。ランタイムを起動する前(スプラッシュ)に走る。
    /// <list type="number">
    /// <item>ビルドの解決結果(ResolvedPlugins.json)がこのプロジェクトの選択(.znproj の [Plugins])と違う
    /// → 「生成し直してビルド / このまま続ける」</item>
    /// <item>有効なモジュールが無効なプラグインを必要としている → 「B を有効にする / A を無効にする / キャンセル」。
    /// 答えは .znproj に書き残し(黙って自動で有効化しない)、生成し直してビルドする</item>
    /// </list>
    /// 生成が無効な依存で止まれば解決結果にそれが書かれるので、もう一度聞く(数回で打ち切る)。
    /// </summary>
    internal static class PluginSelectionFlow
    {
        private const int MaxRounds = 4;

        public static async Task RunAsync(Window owner, string projectFile, Action<string> progress, CancellationToken cancellationToken)
        {
            string? engineRoot = EngineTools.EngineRootDir;
            if (engineRoot == null || !File.Exists(projectFile))
            {
                return;
            }

            for (int round = 0; round < MaxRounds; round++)
            {
                if (!ResolvedPlugins.TryLoad(engineRoot, out ResolvedPlugins? resolved, out _))
                {
                    return; // まだ一度も生成していない(開発の初回)。起動は止めない。
                }
                ZenProject.TryLoad(projectFile, out ZenProject project);
                PluginSelectionReport report = resolved!.CompareWith(project.Plugins);
                if (report.IsConsistent)
                {
                    return;
                }

                if (report.DisabledDependencies.Count > 0)
                {
                    DisabledPluginDependency dependency = report.DisabledDependencies[0];
                    PluginDependencyChoice choice = await PluginSelectionDialog.AskDependencyAsync(owner, dependency);
                    switch (choice)
                    {
                        case PluginDependencyChoice.EnableRequired:
                            ProjectPluginSelection.Set(projectFile, dependency.Plugin, true);
                            break;
                        case PluginDependencyChoice.DisableRequirer:
                            ProjectPluginSelection.Set(projectFile, dependency.RequiredBy, false);
                            break;
                        default:
                            return;
                    }
                }
                else if (!await PluginSelectionDialog.AskRebuildAsync(owner, report))
                {
                    return;
                }

                var rebuild = new NativeRebuild(engineRoot, projectFile,
                    Path.Combine(EditorPaths.SavedDir, "Logs", "PluginRebuild.log"));
                progress("Regenerating project files (plugins)");
                if (!await rebuild.GenerateAsync(cancellationToken))
                {
                    // 無効な依存で止まったなら解決結果に書かれている → 次の周回で聞く。それ以外の失敗は伝えて終える。
                    if (ResolvedPlugins.TryLoad(engineRoot, out ResolvedPlugins? after, out _)
                        && after!.DisabledDependencies.Count > 0)
                    {
                        continue;
                    }
                    await PluginSelectionDialog.ShowFailureAsync(owner, "プロジェクトファイルの生成に失敗しました。", rebuild.LogFile);
                    return;
                }
                progress("Building native modules (plugins)");
                if (!await rebuild.BuildAsync(cancellationToken))
                {
                    await PluginSelectionDialog.ShowFailureAsync(owner, "ネイティブのビルドに失敗しました。", rebuild.LogFile);
                    return;
                }
            }
        }
    }

    internal enum PluginDependencyChoice
    {
        Cancel = 0, // ShowDialog が結果なしで閉じられたとき(× / Esc)= 何も変えない
        EnableRequired,
        DisableRequirer,
    }

    /// <summary>プラグインの確認ダイアログ(エディタ共通の <see cref="ZenDialogWindow"/>)。</summary>
    internal sealed class PluginSelectionDialog : ZenDialogWindow
    {
        private PluginSelectionDialog(string title, IEnumerable<string> lines)
        {
            Title = title;
            Width = 560;
            SizeToContent = SizeToContent.Height;
            var body = new StackPanel { Spacing = 8 };
            foreach (string line in lines)
            {
                body.Children.Add(new TextBlock { Text = line, TextWrapping = TextWrapping.Wrap });
            }
            SetBody(body);
        }

        public static Task<PluginDependencyChoice> AskDependencyAsync(Window owner, DisabledPluginDependency dependency) =>
            CreateDependencyDialog(dependency).ShowDialog<PluginDependencyChoice>(owner);

        /// <summary>依存の確認ダイアログ(表示はしない。依存元が本体のモジュールなら「依存元を無効にする」は出さない)。</summary>
        internal static PluginSelectionDialog CreateDependencyDialog(DisabledPluginDependency dependency)
        {
            var dialog = new PluginSelectionDialog("プラグインの依存", new[]
            {
                $"{dependency.RequiredBy} は {dependency.Plugin} を必要としますが、{dependency.Plugin} はこのプロジェクトで無効です"
                    + $"({dependency.RequiredByModule} → {dependency.Module})。",
                "選んだ内容はプロジェクトファイル(.znproj の [Plugins])に書き、プロジェクトファイルの生成とネイティブのビルドをやり直します。",
            });
            dialog.AddButton($"{dependency.Plugin} を有効にする", ZenDialogButtonKind.Primary,
                () => dialog.Close(PluginDependencyChoice.EnableRequired));
            if (dependency.RequiredByPlugin)
            {
                dialog.AddButton($"{dependency.RequiredBy} を無効にする", ZenDialogButtonKind.Secondary,
                    () => dialog.Close(PluginDependencyChoice.DisableRequirer));
            }
            Button cancel = dialog.AddButton("キャンセル", ZenDialogButtonKind.Cancel, () => dialog.Close(PluginDependencyChoice.Cancel));
            dialog.Opened += (_, _) => cancel.Focus();
            return dialog;
        }

        public static async Task<bool> AskRebuildAsync(Window owner, PluginSelectionReport report)
        {
            var dialog = new PluginSelectionDialog("プラグインの選択とビルドが違います",
                report.Describe().Append("このプロジェクトの選択でプロジェクトファイルを生成し直し、ネイティブをビルドしますか?"));
            dialog.AddButton("生成し直してビルド", ZenDialogButtonKind.Primary, () => dialog.Close(true));
            Button keep = dialog.AddButton("このまま続ける", ZenDialogButtonKind.Cancel, () => dialog.Close(false));
            dialog.Opened += (_, _) => keep.Focus();
            return await dialog.ShowDialog<bool>(owner);
        }

        public static Task ShowFailureAsync(Window owner, string message, string logFile)
        {
            var dialog = new PluginSelectionDialog("プラグイン", new[] { message, $"詳細: {logFile}" });
            dialog.AddButton("閉じる", ZenDialogButtonKind.Cancel, () => dialog.Close());
            return dialog.ShowDialog(owner);
        }
    }
}
