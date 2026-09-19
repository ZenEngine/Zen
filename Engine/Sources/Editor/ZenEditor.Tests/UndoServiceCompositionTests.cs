using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    public class UndoServiceCompositionTests
    {
        [Fact]
        public void SharedHistory_LogsObserverFailuresAndRetainsUndo()
        {
            var services = new ServiceCollection();
            new EditorServicesModule().RegisterServices(services);
            using ServiceProvider provider = services.BuildServiceProvider();
            IUndoRedo history = provider.GetRequiredService<IUndoRedo>();
            ILogService log = provider.GetRequiredService<ILogService>();
            Assert.Same(history, provider.GetRequiredService<IUndoRedo>());
            history.Changed += () => throw new InvalidOperationException("view refresh failed");

            history.Push("Edit", () => { }, () => { });

            Assert.True(history.CanUndo);
            Assert.False(history.IsFaulted);
            Assert.Single(history.History);
            LogEntry error = Assert.Single(log.Snapshot());
            Assert.Equal(LogLevel.Error, error.Level);
            Assert.Equal("UndoRedo", error.Category);
            Assert.Contains("view refresh failed", error.Message);
        }
    }
}
