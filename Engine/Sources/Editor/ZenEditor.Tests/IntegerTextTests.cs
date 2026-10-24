using Xunit;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 64 ビットの整数を double を経由せずに読む(#60)。<see cref="IntegerText"/> と、それを使う <see cref="PropertyValueJson.Import"/>
    /// (詳細パネルの貼り付け・Prefab の上書きの再適用)の文字列の入力。
    /// </summary>
    public sealed class IntegerTextTests
    {
        private const long AllBlock = unchecked((long)0xAAAA_AAAA_AAAA_AAAAul);

        [Fact]
        public void ParsesExactly()
        {
            (string Text, IntegerType Type, long Expected)[] cases =
            {
                ("12297829382473034410", IntegerType.UInt64, AllBlock),
                ("12297829382473034410.0", IntegerType.UInt64, AllBlock),
                ("18446744073709551615", IntegerType.UInt64, -1L),
                ("9007199254740993", IntegerType.Int64, 9007199254740993L), // 2^53 + 1(double では 2^53 に丸まる)
                ("-9223372036854775808", IntegerType.Int64, long.MinValue),
                ("1e3", IntegerType.Int32, 1000L),
                ("1E+003", IntegerType.Int32, 1000L),
                (".1e1", IntegerType.Int32, 1L),                            // 整数部の無い表記
                ("1000000000000000000000e-3", IntegerType.Int64, 1000000000000000000L),
                ("-0.0e30", IntegerType.UInt64, 0L),
                (" 42 ", IntegerType.Int32, 42L),                            // 前後の空白は無視する
            };
            foreach ((string text, IntegerType type, long expected) in cases)
            {
                Assert.True(IntegerText.TryParse(text, type, out long value), $"読めるはず: \"{text}\" ({type})");
                Assert.Equal(expected, value);
            }
        }

        [Fact]
        public void RejectsNonIntegersAndOutOfRange()
        {
            (string Text, IntegerType Type)[] cases =
            {
                ("1.5", IntegerType.Int32),                            // 整数でない
                ("-1", IntegerType.UInt64),                            // 符号なしに負の数
                ("18446744073709551616", IntegerType.UInt64),          // ulong の最大 + 1
                ("9223372036854775808", IntegerType.Int64),            // long の最大 + 1(負の数として取り込まない)
                ("abc", IntegerType.Int64),
                ("", IntegerType.Int64),
                ("1e-29", IntegerType.Int64),                          // 丸めて 0 にしない
                ("1.00000000000000000000000000001", IntegerType.Int64), // 丸めて 1 にしない
                ("1e400", IntegerType.Int64),
                ("NaN", IntegerType.Int64),
                ("1e99999999999", IntegerType.Int64),                  // 指数が int に入らない
                ("1e-2147483648", IntegerType.Int64),                  // 指数の下端(例外にしない)
                ("1e-99999999999999999999", IntegerType.Int64),        // 指数が long にも入らない
                ("１", IntegerType.Int64),                         // 全角の数字(例外にしない)
                (".", IntegerType.Int64),
                ("1e", IntegerType.Int64),                             // 指数の数字が無い
                ("1e+", IntegerType.Int64),
                ("--1", IntegerType.Int64),
                ("1 2", IntegerType.Int64),
            };
            foreach ((string text, IntegerType type) in cases)
            {
                Assert.False(IntegerText.TryParse(text, type, out _), $"弾くはず: \"{text}\" ({type})");
            }
        }

        [Fact]
        public void Import_ReadsUInt64StringsAboveLongMaxWithoutLosingBits()
        {
            var registry = new TypeRegistry("test", System.Array.Empty<ZnType>());
            ZnTypeRef uint64 = ZnTypeRef.Integer(IntegerType.UInt64);

            PropertyValue? imported = PropertyValueJson.Import("\"12297829382473034410\"", uint64, registry);
            Assert.Equal(AllBlock, Assert.IsType<ScalarValue>(imported).AsInt());

            // 書き出し(Export)は long のビットパターン = 負の数。そのまま貼り付けて往復する。
            string exported = PropertyValueJson.Export(new ScalarValue(AllBlock));
            Assert.Equal(AllBlock, Assert.IsType<ScalarValue>(PropertyValueJson.Import(exported, uint64, registry)).AsInt());

            // Int64 の欄に long に入らない値は、負の数に化けさせず既定値(0)にする。
            ZnTypeRef int64 = ZnTypeRef.Integer(IntegerType.Int64);
            Assert.Equal(0L, Assert.IsType<ScalarValue>(PropertyValueJson.Import("12297829382473034410", int64, registry)).AsInt());
            Assert.Equal(9007199254740993L,
                Assert.IsType<ScalarValue>(PropertyValueJson.Import("\"9007199254740993\"", int64, registry)).AsInt());
        }
    }
}
