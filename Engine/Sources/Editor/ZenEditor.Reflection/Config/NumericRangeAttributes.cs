using System;

namespace ZenEditor.Reflection.Config
{
    /// <summary>編集値の下限(ハードクランプ)。UE の ClampMin 相当。</summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class MinAttribute : Attribute
    {
        public MinAttribute(double value) => Value = value;
        public double Value { get; }
    }

    /// <summary>編集値の上限(ハードクランプ)。UE の ClampMax 相当。</summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class MaxAttribute : Attribute
    {
        public MaxAttribute(double value) => Value = value;
        public double Value { get; }
    }

    /// <summary>スライダ等 UI 上の下限(ソフト。クランプはしない)。UE の UIMin 相当。</summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class UIMinAttribute : Attribute
    {
        public UIMinAttribute(double value) => Value = value;
        public double Value { get; }
    }

    /// <summary>スライダ等 UI 上の上限(ソフト。クランプはしない)。UE の UIMax 相当。</summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class UIMaxAttribute : Attribute
    {
        public UIMaxAttribute(double value) => Value = value;
        public double Value { get; }
    }
}
