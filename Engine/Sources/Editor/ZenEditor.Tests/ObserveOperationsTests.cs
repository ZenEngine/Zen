using System;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Editor.Handlers;

namespace ZenEditor.Tests
{
    /// <summary>観察系 operation の「直接 handler」テスト(Docs/Design/Operations.md §7 の第 1 層)。</summary>
    public class ObserveOperationsTests
    {
        private static OperationContext Ctx() => new(CancellationToken.None);

        [Fact]
        public async Task LogTail_FiltersByLevelSourceCategory_AndTakesTail()
        {
            var log = new LogService();
            log.Log(LogLevel.Info, "a", "LogA", "Editor");
            log.Log(LogLevel.Warning, "b", "LogB", "Runtime");
            log.Log(LogLevel.Error, "c", "LogB", "Runtime");
            log.Log(LogLevel.Debug, "d", "LogC", "Python");
            var handler = new LogTailHandler(log);

            LogTailResponse all = await handler.HandleAsync(new LogTailRequest { Count = 2 }, Ctx());
            Assert.Equal(4, all.Total);
            Assert.Equal(new[] { "c", "d" }, all.Entries.Select(e => e.Message)); // 末尾 2 件

            LogTailResponse warn = await handler.HandleAsync(new LogTailRequest { MinLevel = "warning" }, Ctx());
            Assert.Equal(new[] { "b", "c" }, warn.Entries.Select(e => e.Message));

            LogTailResponse runtime = await handler.HandleAsync(new LogTailRequest { Source = "runtime", Category = "logb" }, Ctx());
            Assert.Equal(2, runtime.Total);

            OperationException ex = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new LogTailRequest { MinLevel = "loud" }, Ctx()));
            Assert.Equal(OperationExitCode.InvalidArguments, ex.ExitCode);
        }

        [Fact]
        public void SceneDumpBuilder_RespectsDepth_AndEntityCap()
        {
            var leaf = new Entity("leaf") { Id = new EntityId(3) };
            var child = new Entity("child", leaf) { Id = new EntityId(2) };
            var root = new Entity("root", child) { Id = new EntityId(1) };
            var other = new Entity("other") { Id = new EntityId(4) };

            var unlimited = new SceneDumpBuilder(int.MaxValue, includeComponents: false, maxEntities: 100);
            var dto = unlimited.Build(new[] { root, other });
            Assert.False(unlimited.Truncated);
            Assert.Equal(2, dto.Count);
            Assert.Equal("leaf", dto[0].Children[0].Children[0].Name);
            Assert.Equal(3, dto[0].Children[0].Children[0].Id);
            Assert.Null(dto[0].Components); // --components 無しは値を含めない

            var shallow = new SceneDumpBuilder(1, includeComponents: false, maxEntities: 100);
            var d1 = shallow.Build(new[] { root });
            Assert.True(shallow.Truncated);
            Assert.Empty(d1[0].Children);

            var capped = new SceneDumpBuilder(int.MaxValue, includeComponents: false, maxEntities: 2);
            var d2 = capped.Build(new[] { root, other });
            Assert.True(capped.Truncated);
            Assert.Single(d2); // root + child で上限
        }

        [Fact]
        public void ObserveContracts_AreEditorTargetAndReadOnly()
        {
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            foreach (string name in new[] { "log.tail", "assets.find", "scene.dump", "selection.get" })
            {
                Assert.True(catalog.TryGet(name, out OperationDescriptor d), name);
                Assert.Equal(OperationTarget.Editor, d.Target);
                Assert.True(d.ReadOnly, name);
            }
        }
    }
}
