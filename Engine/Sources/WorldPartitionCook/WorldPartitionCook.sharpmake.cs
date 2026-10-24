namespace Zen
{
    // World Partition の cook 側(Docs/Design/WorldPartition.md §14.2)。cook 済みのレベルのエンティティ列('ZPFB')を読み、
    // 常時常駐の列とセルごとの塊(エンティティ列 / 静的ジオメトリ)へ分ける。判定(静的にしてよいか・どの格子か)は
    // ここで 1 回だけ行い、結果を目録('ZNWP')へ書く(ランタイムは判定しない)。PrefabCookHost が呼ぶ。
    [Sharpmake.Generate]
    public class WorldPartitionCookProject : CommonProject
    {
        public WorldPartitionCookProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "WorldPartitionCook";
        }

        public override ModuleRole Role => ModuleRole.Cook;

        protected override string ModuleApiName => "WORLDPARTITIONCOOK";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");

            conf.AddPublicDependency<WorldPartitionProject>(target);
            conf.AddPublicDependency<EngineProject>(target);
            conf.AddPrivateDependency<FileSystemProject>(target);
            conf.AddPrivateDependency<CoreProject>(target);
        }
    }
}
