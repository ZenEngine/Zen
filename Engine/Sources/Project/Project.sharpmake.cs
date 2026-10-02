namespace Zen
{
    [Sharpmake.Generate]
    public class ProjectProject : CommonProject
    {
        public ProjectProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Project";
        }

        // Debug=DLL(モジュラー)、それ以外=Lib(EXE に静的リンク)。エンジン本体・プラグインと同じ規則。
        // モノリシック構成で DLL にすると、エンジン一式(Core・確保器・ログ・CVar・Tracy)の 2 組目を DLL が抱える
        // (Tracy は FreeLibrary 時にローダーロック下で自分のスレッドを待ってデッドロックする)。
        protected override string ModuleApiName => "PROJECT";

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Project";

            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/Public");
            // DLL 構成(Debug)では ModuleManager::LoadModule が読む DLL なので InitializeModule/DestroyModule を
            // エクスポートさせる。静的 Lib 構成では静的 registrar が正(付けると operator new/delete が EXE と重複する)。
            if (conf.Output == Configuration.OutputType.Dll)
            {
                conf.Defines.Add("ZEN_DYNAMIC_MODULE=1");
            }
            conf.AddPrivateDependency<EngineProject>(target);
        }
    }
}
