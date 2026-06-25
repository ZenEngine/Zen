using System;
using System.Collections.Generic;
using System.CommandLine;
using System.Reflection;
using ZenEditor.Cli.Sdk;

namespace ZenEditor.CLI
{
    /// <summary>
    /// ロード済みアセンブリの <c>[assembly: CliCommandFactory]</c>(ソースジェネレータが生成)を読み、
    /// factory から <see cref="Command"/> を構築する。<b>型走査しない</b>。
    /// 将来: project-scoped で有効化したプラグインのアセンブリも対象に加える。
    /// </summary>
    internal static class CommandRegistry
    {
        public static IEnumerable<Command> Collect(IServiceProvider services, IEnumerable<Assembly> pluginAssemblies)
        {
            foreach (Assembly asm in CommandAssemblies(pluginAssemblies))
            {
                CliCommandFactoryAttribute? attr = asm.GetCustomAttribute<CliCommandFactoryAttribute>();
                if (attr?.FactoryType is { } factoryType
                    && Activator.CreateInstance(factoryType) is ICliCommandFactory factory)
                {
                    foreach (Command command in factory.Create(services))
                    {
                        yield return command;
                    }
                }
            }
        }

        private static IEnumerable<Assembly> CommandAssemblies(IEnumerable<Assembly> pluginAssemblies)
        {
            yield return Assembly.GetExecutingAssembly(); // 組込み(import / cook)
            foreach (Assembly plugin in pluginAssemblies) // project-scoped で有効化したプラグイン
            {
                yield return plugin;
            }
        }
    }
}
