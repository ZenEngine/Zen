
using Sharpmake;
using System;
using System.Collections.Generic;
using System.Diagnostics;

namespace Zen
{
    [Fragment, Flags]
    public enum Optimization
    {
        Debug = 1 << 0,
        Profile = 1 << 2,
        Retail = 1 << 3
    }

    [Fragment, Flags]
    public enum GraphicAPI
    {
        DirectX12 = 0x01,
        Vulkan    = 0x02,
        Metal     = 0x04
    }

    [Fragment, Flags]
    public enum MemoryAllocator
    {
        System = 1 << 0,
        Mimalloc = 1 << 1
    }

    [DebuggerDisplay("\"{Platform}_{DevEnv}\" {Name}")]
    public class CommonTarget : Sharpmake.ITarget
    {
        public Platform Platform;
        public DevEnv DevEnv;
        public Optimization Optimization;
        public Blob Blob;
        public BuildSystem BuildSystem;
        public GraphicAPI GraphicAPI;
        public MemoryAllocator MemoryAllocator;

        public CommonTarget() { }

        public CommonTarget(
            Platform platform,
            DevEnv devEnv,
            Optimization optimization,
            Blob blob,
            BuildSystem buildSystem,
            GraphicAPI graphicAPI,
            MemoryAllocator memoryAllocator
        )
        {
            Platform = platform;
            DevEnv = devEnv;
            Optimization = optimization;
            Blob = blob;
            BuildSystem = buildSystem;
            GraphicAPI = graphicAPI;
            MemoryAllocator = memoryAllocator;
        }

        public override string Name
        {
            get
            {
                var nameParts = new List<string>
                {
                    Optimization.ToString()
                };
                return string.Join(" ", nameParts);
            }
        }

        public string SolutionPlatformName
        {
            get
            {
                var nameParts = new List<string>();

                nameParts.Add(Platform.ToString());

                return string.Join("_", nameParts);
            }
        }

        /// <summary>
        /// returns a string usable as a directory name, to use for instance for the intermediate path
        /// </summary>
        public string DirectoryName
        {
            get
            {
                var dirNameParts = new List<string>();

                dirNameParts.Add(Platform.ToString());
                dirNameParts.Add(Optimization.ToString());
                dirNameParts.Add(BuildSystem.ToString());

                return string.Join("_", dirNameParts);
            }
        }

        public override Sharpmake.Optimization GetOptimization()
        {
            switch (Optimization)
            {
                case Optimization.Debug:
                    return Sharpmake.Optimization.Debug;
                case Optimization.Profile:
                case Optimization.Retail:
                    return Sharpmake.Optimization.Release;
                default:
                    throw new NotSupportedException("Optimization value " + Optimization.ToString());
            }
        }

        public override Platform GetPlatform()
        {
            return Platform;
        }

        public static CommonTarget[] GetDefaultTargets()
        {
            var result = new List<CommonTarget>();
            result.AddRange(GetWin64Targets());
            return result.ToArray();
        }

        public static CommonTarget[] GetWin64Targets()
        {
            var defaultTarget = new CommonTarget(
                Platform.win64,
                DevEnv.vs2026,
                Optimization.Debug | Optimization.Profile | Optimization.Retail,
                Blob.NoBlob,
                BuildSystem.MSBuild,
                GraphicAPI.DirectX12,
                MemoryAllocator.System
            );

            // make a fastbuild version of the target
            //var fastBuildTarget = (CommonTarget)defaultTarget.Clone(
            //    Blob.FastBuildUnitys,
            //    BuildSystem.FastBuild
            //);

            //return new[] { defaultTarget, fastBuildTarget };
            return new[] { defaultTarget };
        }
    }
}
