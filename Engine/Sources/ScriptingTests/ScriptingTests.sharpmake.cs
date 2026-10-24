using System.IO;
using Sharpmake;

namespace Zen
{
    [Sharpmake.Generate]
    public class ScriptingTestsProject : CommonProject
    {
        public ScriptingTestsProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "ScriptingTests";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            EnableSharedTestPch(conf);

            conf.SolutionFolder = "Tests";
            conf.Output = Configuration.OutputType.Exe;

            conf.AddPrivateDependency<ScriptingProject>(target);
            conf.AddPrivateDependency<EngineProject>(target);
            // ScriptSpawnPrefabTest が cooked prefab('ZPFB')を BinaryWriter/SaveTagged で書く。
            conf.AddPrivateDependency<FileSystemProject>(target);
            // ScriptAnimEventTest が SkeletonData/AnimClipData(マーカー付き)を構築する。
            conf.AddPrivateDependency<MeshCookProject>(target);
            // ScriptCharacterPhysicsTest が WorldPhysicsAttachment(CharacterVirtual)を駆動する。
            conf.AddPrivateDependency<PhysicsIntegrationProject>(target);
            conf.AddPrivateDependency<NavigationIntegrationProject>(target); // ScriptNavigationTest(C# のナビ)
            // ScriptSchemaHierarchyTest がスクリプト型 schema(JSON)を読む。
            conf.AddPrivateDependency<JsonProject>(target);
            conf.AddPrivateDependency<GoogleTestProject>(target);
            conf.AddPrivateDependency<TestingProject>(target); // ZenTestPCH.h
            conf.Options.Add(Sharpmake.Options.Vc.Compiler.JumboBuild.Disable);

            // テストが実行時に読む C# の成果物(ZenManaged.dll + SelfTest スクリプト・SourceGen / Zen.StateMachine.dll)を、
            // テストのビルドの前に必ず作る(作れなければビルドが失敗する = テストが黙って SKIP しない)。
            // 出力先は**テスト専用**の <テスト exe の場所>/managed-tests(ZenManagedOutputRoot)。ランタイム・エディタが読む
            // <Engine>/binaries/managed とは別なので、それらが DLL を読み込み中でもロックに当たらない。テストは
            // ScriptHostDesc::managedDirectory でここを指す(ScriptTestHostDesc()。ScriptTestManagedDirectory.h)。差分が無ければ dotnet build はすぐ終わる。
            // サンプルの Game.dll(Samples/Sandbox)はリポジトリに含まれない(.gitignore)ので作らない = それを使うテストはサンプルが無ければ SKIP。
            // EventPreBuild は Sharpmake が行を並べ替えるので、順序が要るものは 1 行(&&)にまとめる。
            // 出力の根は末尾の \ を付けずに渡す(cmd の引用符の直前の \ を避ける。csproj 側で EnsureTrailingSlash)。
            string managedRoot = Path.Combine(Globals.RootDirectory, "Sources", "Managed");
            string[] ordered =
            {
                Path.Combine(managedRoot, "ZenManaged", "ZenManaged.csproj"),
                Path.Combine(managedRoot, "Zen.StateMachine", "Zen.StateMachine.csproj"),
            };
            conf.EventPreBuild.Add(string.Join(" && ", System.Array.ConvertAll(ordered,
                csproj => "dotnet build \"" + csproj + "\" --nologo -v q \"-p:ZenManagedOutputRoot=$(OutDir)managed-tests\""))
                + " || exit /b 1");
        }
    }
}
