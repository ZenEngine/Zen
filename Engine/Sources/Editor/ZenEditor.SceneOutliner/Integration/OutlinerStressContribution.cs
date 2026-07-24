using System;
using System.Collections.Generic;
using System.Diagnostics;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
using ZenEditor.SceneOutliner.ViewModels;

namespace ZenEditor.SceneOutliner.Integration
{
    /// <summary>
    /// アウトライナーの負荷試験。合成した巨大エンティティツリー(オープンワールド級)を
    /// その場でアクティブシーンに差し込み、<see cref="SceneOutlinerViewModel.Populate"/>
    /// + TreeDataGrid のフラット化が固まらないかを確認する。
    ///
    /// 注入はディスクを介さない: 合成 <see cref="LevelAsset"/> を <see cref="IAssetManager.Register{T}"/> で
    /// キャッシュへ入れ、その id で <see cref="ISceneService.OpenSceneAsync"/> を呼ぶとキャッシュヒットで開く。
    /// </summary>
    internal sealed class OutlinerStressContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IAssetManager _assets;
        private readonly ISceneService _scene;
        private readonly ILogService _log;

        public OutlinerStressContribution(
            ICommandRegistry commands, IMenuService menus,
            IAssetManager assets, ISceneService scene, ILogService log)
        {
            _commands = commands;
            _menus = menus;
            _assets = assets;
            _scene = scene;
            _log = log;
        }

        public void Contribute()
        {
            foreach (int count in new[] { 10_000, 100_000, 500_000 })
            {
                int n = count; // クロージャ捕捉用
                _commands.Register(new CommandDescriptor
                {
                    Id = $"Debug.StressOutliner.{n}",
                    Title = $"Stress Outliner ({n:N0})",
                    Category = "Debug",
                    CanExecute = _ => true,
                    Execute = _ => RunStress(n),
                });
                _menus.Menu(MenuIds.OutlinerContextMenu).Section("Debug").Add($"Debug.StressOutliner.{n}");
            }
        }

        // 合成シーンを構築 → キャッシュ登録 → 開く。build と open→populate の所要を Output Log に出す。
        private async void RunStress(int count)
        {
            _log.Log(LogLevel.Info, $"building {count:N0} entities…", "LogStress", "Outliner");

            var build = Stopwatch.StartNew();
            LevelAsset world = BuildStressScene(count);
            build.Stop();

            AssetId id = AssetId.New();
            _assets.Register(id, world);

            var open = Stopwatch.StartNew();
            await _scene.OpenSceneAsync((AssetId<LevelAsset>)id); // ActiveSceneChanged → outliner が Populate を Post

            // outliner の Populate(Normal 優先)より後ろで計測を確定する(Background は Normal 完了後に走る)。
            // ここで体感する固まりが build 後の Populate + TreeDataGrid フラット化のコスト。
            Dispatcher.UIThread.Post(() =>
            {
                open.Stop();
                _log.Log(LogLevel.Info,
                    $"{count:N0} entities — build {build.ElapsedMilliseconds}ms, open+populate {open.ElapsedMilliseconds}ms",
                    "LogStress", "Outliner");
            }, DispatcherPriority.Background);
        }

        // total 個ぴったりのエンティティを分岐 8 の平衡木で作る。ルート数を絞って深い木にし、
        // 既定全展開(Populate が IsExpanded=true を撒く)での最悪ケースを再現する。
        private static LevelAsset BuildStressScene(int total)
        {
            var world = new LevelAsset { Name = $"Stress ({total:N0})" };
            if (total <= 0)
            {
                return world;
            }

            const int branch = 8;
            int next = 0;
            int rootCount = Math.Max(1, total / (branch * branch));
            var frontier = new Queue<Entity>();

            for (int i = 0; i < rootCount && next < total; i++)
            {
                world.Entities.Add(NewEntity(ref next));
                frontier.Enqueue(world.Entities[^1]);
            }
            while (next < total && frontier.Count > 0)
            {
                Entity parent = frontier.Dequeue();
                for (int i = 0; i < branch && next < total; i++)
                {
                    Entity child = NewEntity(ref next);
                    parent.Children.Add(child);
                    frontier.Enqueue(child);
                }
            }
            return world;
        }

        // 非 null の Payload を必ず持たせる。選択はモデル層(ISelectionService)に Payload 単位で載るため、
        // null だと選択も Undo(選択復元)も効かない。実シーンの Entity に倣ってダミーを与え試験対象にする。
        private static Entity NewEntity(ref int index)
        {
            string name = "E" + index++;
            return new Entity { Name = name, TypeLabel = "Actor", Payload = new object() };
        }
    }
}
