using System;

namespace ZenEditor.Core
{
    /// <summary>
    /// <typeparamref name="T"/> を継承/実装する型だけを保持できる型ハンドル(UE の <c>TSubclassOf&lt;T&gt;</c> 相当)。
    /// 生の <see cref="Type"/> 渡しを避け「これは T の派生型」を API の型で表明する。
    /// コンパイル時に型が分かるなら <see cref="Of{TDerived}"/>、実行時 <see cref="Type"/> しか無いなら
    /// コンストラクタ(/明示キャスト)で受ける(非派生は <see cref="ArgumentException"/>)。
    /// </summary>
    public readonly struct SubclassOf<T> : IEquatable<SubclassOf<T>> where T : class
    {
        /// <summary>保持する型(未設定は null)。常に T へ代入可能であることが保証される。</summary>
        public Type? Type { get; }

        public SubclassOf(Type? type)
        {
            if (type is not null && !typeof(T).IsAssignableFrom(type))
            {
                throw new ArgumentException($"'{type}' does not derive from '{typeof(T)}'.", nameof(type));
            }
            Type = type;
        }

        public bool IsValid => Type is not null;

        /// <summary>コンパイル時保証付きの生成(<typeparamref name="TDerived"/> : T)。最も安全。</summary>
        public static SubclassOf<T> Of<TDerived>() where TDerived : class, T => new(typeof(TDerived));

        /// <summary>Type からは明示キャスト(実行時チェック)。暗黙変換は事故るので持たない。</summary>
        public static explicit operator SubclassOf<T>(Type type) => new(type);

        /// <summary>Type を要求する API へはそのまま渡せる。</summary>
        public static implicit operator Type?(SubclassOf<T> value) => value.Type;

        public bool Equals(SubclassOf<T> other) => Type == other.Type;

        public override bool Equals(object? obj) => obj is SubclassOf<T> other && Equals(other);

        public override int GetHashCode() => Type?.GetHashCode() ?? 0;

        public override string ToString() => Type?.FullName ?? "<null>";
    }
}
