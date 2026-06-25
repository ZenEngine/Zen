using System;
using System.Collections.Generic;
using System.CommandLine;

namespace ZenEditor.Cli.Sdk
{
    /// <summary>
    /// 1アセンブリ分のコマンドを構築する入口。**ソースジェネレータが自動生成**し、
    /// <see cref="CliCommandFactoryAttribute"/> で指し示す。各コマンドの System.CommandLine 組み立て・
    /// コンストラクタ注入(<paramref name="services"/> は生成コード内部のみで使用)・属性束縛・Execute 呼び出しは
    /// 生成コードが行う。<see cref="IServiceProvider"/> は作者の API には現れない。
    /// </summary>
    public interface ICliCommandFactory
    {
        IEnumerable<Command> Create(IServiceProvider services);
    }
}
