using System.Collections.Generic;
using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// 与えられたモジュール群の <see cref="IModule.RegisterServices"/> を必ず実行する。
    /// </summary>
    public static class ModuleManager
    {
        public static void RegisterAll(IServiceCollection services, IEnumerable<IModule> modules)
        {
            foreach (IModule module in modules)
            {
                module.RegisterServices(services);
            }
        }
    }
}
