using Xunit;

namespace ZenManaged.Tests;

/// <summary>ZLog の文脈(GameplayScriptingModel.md §7.7)。ホスト無しでは標準エラーへ同じ形で出る。</summary>
[Collection(ConsoleErrorCollection.Name)]
public sealed class ZLogTests
{
    [Fact]
    public void EntityContextIsPrefixed()
    {
        string written = Capture(() => ZLog.Warning("鍵が無い", new Entity(42)));
        Assert.Equal("[Entity 42] 鍵が無い", written.TrimEnd());
    }

    [Fact]
    public void NoContextWritesMessageOnly()
    {
        string written = Capture(() => ZLog.Info("開いた"));
        Assert.Equal("開いた", written.TrimEnd());
    }

    [Fact]
    public void NullComponentContextIsAnArgumentError()
    {
        Assert.Throws<ArgumentNullException>(() => ZLog.Error("x", (Component)null!));
    }

    private static string Capture(Action action)
    {
        TextWriter previous = Console.Error;
        using var writer = new StringWriter();
        Console.SetError(writer);
        try
        {
            action();
        }
        finally
        {
            Console.SetError(previous);
        }
        return writer.ToString();
    }
}

/// <summary>Console.Error を差し替えるテストは並列に走らせない(他のテストのホスト無しのログが混ざる)。</summary>
[CollectionDefinition(Name, DisableParallelization = true)]
public sealed class ConsoleErrorCollection
{
    public const string Name = "ConsoleError";
}
