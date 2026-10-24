using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class DevelopmentProject : CommonProject
    {
        public DevelopmentProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Development";
        }

        // ModuleApiName は付けない(= 常に Lib)。公開シンボルを持たず、コマンドレットは reflection 経由でのみ
        // 発見されるため。DLL 化すると「誰も import しない DLL は自動ロードされない」=登録子が走らない問題が出る。
        // 代わりに Entry が全構成で whole-archive して自己登録 TU の生存を保証する。

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Engine";

            // 公開ヘッダは無い(コマンドレットは Private のみ)。依存はすべて .cpp 内で使う private 依存。
            conf.AddPrivateDependency<EngineProject>(target);     // Commandlet 基底
            conf.AddPrivateDependency<JsonProject>(target);       // JSON 書き出し
            conf.AddPrivateDependency<FileSystemProject>(target); // ファイル書き込み
            conf.AddPrivateDependency<CoreProject>(target);       // TypeRegistry / CommandLine / Paths
            conf.AddPrivateDependency<UiCoreProject>(target);     // UiLayoutCookCommandlet(UiLayoutSerializer)
        }
    }
}
