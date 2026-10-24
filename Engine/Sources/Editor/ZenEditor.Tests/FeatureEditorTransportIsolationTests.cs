using System.Linq;
using System.Reflection;
using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 機能エディタはトランスポート(<c>ZenEditor.Ipc</c>)を知らない —— ランタイム操作は
    /// <c>ZenEditor.RuntimePreview.IPreviewCommands</c> / <c>AssetPreviewService</c> の背後に隠す。
    /// アセンブリ参照レベルで固定し、ctor の optional 引数などから再流入したら即検出する
    /// (テスト出力 dir には App の推移参照で全モジュール DLL が揃うので名前ロードで足りる)。
    /// </summary>
    public sealed class FeatureEditorTransportIsolationTests
    {
        [Theory]
        [InlineData("ZenEditor.MaterialEditor")]
        [InlineData("ZenEditor.MaterialInstanceEditor")]
        [InlineData("ZenEditor.PrefabEditor")]
        [InlineData("ZenEditor.UiLayoutEditor")]
        [InlineData("ZenEditor.ScriptingEditor")]
        [InlineData("ZenEditor.ReferenceViewer")]
        public void FeatureEditorAssembly_DoesNotReferenceIpc(string assemblyName)
        {
            Assembly assembly = Assembly.Load(assemblyName);
            AssemblyName[] refs = assembly.GetReferencedAssemblies();
            Assert.DoesNotContain(refs, r => r.Name == "ZenEditor.Ipc");
        }

        /// <summary>抽象の所有者だけがトランスポートを持つ(境界がどこにあるかの宣言)。</summary>
        [Fact]
        public void RuntimePreview_IsTheTransportOwner()
        {
            AssemblyName[] refs = Assembly.Load("ZenEditor.RuntimePreview").GetReferencedAssemblies();
            Assert.Contains(refs, r => r.Name == "ZenEditor.Ipc");
        }
    }
}
