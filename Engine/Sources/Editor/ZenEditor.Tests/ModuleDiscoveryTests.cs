using System.Linq;
using Xunit;
using ZenEditor.Core.Modules;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 自己登録(<c>[Module(kind)]</c> + アセンブリ走査)が kind で正しく発見し、データ層(DataModules)は
    /// 対象外(二重登録しない)ことを保証する。テスト出力 dir には App の推移参照で全モジュール DLL が揃うので、
    /// 実機と同じ走査が効く(=Editor モジュールの DLL も出力にあるため、kind フィルタの検証になる)。
    /// </summary>
    public sealed class ModuleDiscoveryTests
    {
        [Fact]
        public void Discover_RuntimeAndEditor_FindsAllModules_AndNotDataLayer()
        {
            var names = ModuleDiscovery.Discover(ModuleKind.Runtime, ModuleKind.Editor)
                .Select(m => m.GetType().Name)
                .ToHashSet();

            // 編集者は Runtime(ドメイン)+ Editor(UI)の両方を走査する。
            Assert.Contains("AppModule", names);            // Editor
            Assert.Contains("AppIntegrationModule", names); // Editor
            Assert.Contains("ContentBrowserModule", names); // Editor
            Assert.Contains("MaterialEditorModule", names); // Editor
            Assert.Contains("PrefabModule", names);         // Editor
            Assert.Contains("MaterialModule", names);       // Runtime
            Assert.Contains("TextureModule", names);        // Runtime
            Assert.Contains("MeshModule", names);           // Runtime
            Assert.Contains("UiLayoutModule", names);       // Runtime

            // データ層([Module] 属性なし・DataModules で明示登録)は走査対象外。
            Assert.DoesNotContain("ContentModule", names);
            Assert.DoesNotContain("EditorServicesModule", names);
            Assert.DoesNotContain("BuiltinAssetTypesModule", names);
        }

        /// <summary>
        /// ヘッドレス CLI は Runtime だけを走査する: コンテンツドメイン(UI 非依存)は載り、エディタ UI モジュールは
        /// kind で除外される。テスト出力には App(Editor モジュール)の DLL もあるので、これは**物理閉包ではなく
        /// kind フィルタ**が効いていることの検証になる(CLI 本番では物理閉包でも二重に絞られる)。
        /// </summary>
        [Fact]
        public void Discover_RuntimeOnly_FindsContentDomains_NotEditorUi()
        {
            var names = ModuleDiscovery.Discover(ModuleKind.Runtime)
                .Select(m => m.GetType().Name)
                .ToHashSet();

            Assert.Contains("MaterialModule", names);
            Assert.Contains("TextureModule", names);
            Assert.Contains("MeshModule", names);
            Assert.Contains("UiLayoutModule", names);

            // Editor(UI 専用)は kind で除外される(DLL は出力にあるが Runtime 走査には載らない)。
            Assert.DoesNotContain("AppModule", names);
            Assert.DoesNotContain("ContentBrowserModule", names);
            Assert.DoesNotContain("MaterialEditorModule", names);
            Assert.DoesNotContain("DiagnosticsModule", names);
        }

        [Fact]
        public void Discover_IsDeterministic_SortedByFullName()
        {
            var first = ModuleDiscovery.Discover(ModuleKind.Runtime, ModuleKind.Editor)
                .Select(m => m.GetType().FullName).ToList();
            var second = ModuleDiscovery.Discover(ModuleKind.Runtime, ModuleKind.Editor)
                .Select(m => m.GetType().FullName).ToList();

            Assert.Equal(first, second); // 呼ぶたびに同じ順(決定的)
            Assert.Equal(first.OrderBy(n => n, System.StringComparer.Ordinal), first); // FullName 昇順
        }
    }
}
