namespace Zen
{
    // World Partition のランタイム(Docs/Design/WorldPartition.md)。セルの格子・cook が作るセルの目録(manifest)・
    // ストリーミングの状態遷移(source → 目標の状態 → 準備 → 公開)と、セルの中身(エンティティの塊・静的ジオメトリの塊)を
    // World へ出し入れするサブシステム。描画・物理への静的ジオメトリの登録は受け手(sink)の表を通す(Renderer を知らない)。
    [Sharpmake.Generate]
    public class WorldPartitionProject : CommonProject
    {
        public WorldPartitionProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "WorldPartition";
        }

        protected override string ModuleApiName => "WORLDPARTITION";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<EngineProject>(target);
            conf.AddPublicDependency<CoreProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
        }
    }
}
