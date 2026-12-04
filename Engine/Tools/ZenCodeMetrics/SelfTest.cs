using System.Text;

namespace ZenCodeMetrics;

/// <summary>解析とゲートの自己テスト。ゲートより前に毎回走らせる(壊れた検査で緑にしない)。</summary>
internal static class SelfTest
{
    private static int _failed;
    private static int _passed;

    public static bool Run()
    {
        _failed = 0;
        _passed = 0;

        Lines();
        Includes();
        Functions();
        Lexing();
        Globals();
        Preprocessor();
        Unparsed();
        Globs();
        GateRules();
        Rebaseline();

        Console.WriteLine($"[codemetrics] selftest: 成功 {_passed} / 失敗 {_failed}");
        return _failed == 0;
    }

    private static void Check(bool condition, string what)
    {
        if (condition)
        {
            _passed++;
            return;
        }
        _failed++;
        Console.WriteLine($"[codemetrics] selftest 失敗: {what}");
    }

    private static void Equal<T>(T expected, T actual, string what) =>
        Check(EqualityComparer<T>.Default.Equals(expected, actual), $"{what}: 期待 {expected} / 実際 {actual}");

    private static FileMetrics Analyze(string source) => CppAnalyzer.Analyze(Encoding.UTF8.GetBytes(source.Replace("\r\n", "\n")));

    private static string Names(FileMetrics m) => string.Join("|", m.Functions.Select(f => f.Name));
    private static string GlobalNames(FileMetrics m) => string.Join("|", m.Globals.Select(g => g.Name));

    private static void Lines()
    {
        Equal(0, Analyze("").Lines, "空ファイル");
        Equal(2, Analyze("a\nb").Lines, "末尾に改行なし");
        Equal(2, Analyze("a\nb\n").Lines, "末尾に改行あり");
    }

    private static void Includes()
    {
        FileMetrics m = Analyze("""
            #include <a.h>
              #  include "b.h"
            // #include <c.h>
            #includes
            #include <d.h>
            """);
        Equal(3, m.Includes, "#include の数");

        m = Analyze("/* 説明 */ #include <a.h>\n/*\n#include <b.h>\n*/\nconst char* s = \"// not a comment\"; #include <x.h>\n#include \"c//d.h\" // #include <e.h>\n");
        Equal(2, m.Includes, "コメントの後ろの #include を数え、複数行コメントの中の #include を数えない");

        // グローバル変数の数え方(Codex レビューで見つかった見逃し)。
        m = Analyze("""
            namespace zen
            {
            	const Foo* g_a{ nullptr };
            	Foo* const g_b{ nullptr };
            	const Foo* const g_c{ nullptr };
            	const int32_t g_d{ 1 };
            	int32_t g_e{}, g_f{}, *g_g = nullptr;
            	std::map<int32_t, int32_t> g_h{};
            	Pair g_i = Make<A, B>(), g_j{};
            }
            """);
        Equal("g_a|g_e|g_f|g_g|g_h|g_i|g_j", GlobalNames(m), "参照先だけが const のポインタは数える・1 つの宣言の複数の変数を全部数える");
    }

    private static void Functions()
    {
        FileMetrics m = Analyze("""
            namespace zen
            {
            	void Foo::Bar(int32_t a)
            	{
            		if (a) { a++; }
            	}
            }
            """);
        Check(m.Parsed, "基本: 解析できる");
        Equal("Foo::Bar", Names(m), "基本: 関数名");
        Equal(4, m.Functions.Count == 1 ? m.Functions[0].Lines : -1, "基本: 関数の行数(シグネチャから閉じ括弧まで)");
        Equal(3, m.Functions.Count == 1 ? m.Functions[0].StartLine : -1, "基本: 開始行");

        m = Analyze("""
            Foo::Foo(int32_t a) noexcept
            	: _a{ a }
            	, _b(1)
            	, _c{}
            {
            	Init();
            }
            Foo::~Foo() {}
            """);
        Equal("Foo::Foo|Foo::~Foo", Names(m), "コンストラクタの初期化リストの波括弧を本体と取り違えない");
        Equal(7, m.Functions.Count == 2 ? m.Functions[0].Lines : -1, "コンストラクタの行数");

        m = Analyze("""
            struct S final : public Base
            {
            public:
            	void A() {}
            	[[nodiscard]] int32_t B() const { return 1; }
            	template <typename T> T C(T value) { return value; }
            private:
            	int32_t _x{ 0 };
            	InplaceFunction<void(int32_t), 32> _callback{};
            	std::vector<int32_t> _values = { 1, 2 };
            };
            """);
        Equal("A|B|C", Names(m), "クラス内の関数だけを拾う(メンバ変数の初期化子は関数ではない)");
        Equal(0, m.Globals.Count, "メンバ変数はグローバルではない");

        m = Analyze("﻿#include <a.h>\nnamespace zen\n{\n\tZNCLASS()\n\tclass Foo\n\t{\n\t\tZNPROPERTY(Min = 0)\n\t\tint32_t _a{ 0 };\n\t\tZNFUNCTION()\n\t\tvoid Bar() {}\n\t};\n\tint32_t g_value{ 0 };\n}\n");
        Equal("Bar", Names(m), "注釈マクロの付いた型を関数と取り違えない・BOM があっても名前空間を認識する");
        Equal("g_value", GlobalNames(m), "BOM のあるファイルでも変数を数える");
        Equal(1, m.Includes, "BOM の直後の #include を数える");

        m = Analyze("""
            TEST_F(Suite, Name)
            {
            	EXPECT_TRUE(true);
            }
            template <class T> bool operator==(const A<T>& a, const A<T>& b) { return true; }
            template <typename T> struct X { };
            auto Make() -> decltype(auto) { return 1; }
            void Quiet() noexcept(true) {}
            extern "C" { void CFunction() {} }
            enum class E : uint8_t { A, B };
            """);
        Equal("TEST_F(Suite, Name)|operator==|Make|Quiet|CFunction", Names(m), "マクロ・演算子・後置の戻り値・noexcept・extern C");
    }

    private static void Lexing()
    {
        FileMetrics m = Analyze("""
            void F()
            {
            	const char* a{ "}}}" }; // }
            	char b{ '{' };
            	/* { { { */
            	auto c{ R"x(}}})")x" };
            	auto d{ u8R"(}})" };
            	int64_t e{ 1'000'000 };
            	char8_t f{ u8'}' };
            	const char* g{ "\"}" };
            }
            void G() {}
            """);
        Check(m.Parsed, "字句: 解析できる");
        Equal("F|G", Names(m), "字句: 文字列・文字・コメント・生文字列・桁区切りの中の括弧を数えない");
        Equal(11, m.Functions.Count == 2 ? m.Functions[0].Lines : -1, "字句: 関数の行数");
    }

    private static void Globals()
    {
        FileMetrics m = Analyze("""
            namespace zen
            {
            	namespace
            	{
            		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogX, Info, All);
            		int32_t g_a{ 0 };
            		float g_b = 1.0f;
            		const int32_t kC{ 1 };
            		constexpr float kD = 2.0f;
            		extern int32_t g_declared;
            		void Declared(int32_t value);
            		zen::Command g_command{ u8"name", [](int32_t a) { return a; } };
            		Foo* g_pointer{ nullptr };
            		static std::vector<int32_t> g_values;
            		enum class E : uint8_t { A, B };
            		E g_enum{ E::A };
            		using Alias = int32_t;
            		int32_t g_array[4]{};
            		auto g_lambda = [](int32_t a) { return a; };
            		class Forward;
            		template <typename T> concept Releasable = requires(T value) { value.Release(); };
            		struct Local { int32_t member{ 0 }; };
            	}
            	int32_t Foo::s_count = 0;
            	void Function() { static int32_t local{ 0 }; }
            }
            """);
        Check(m.Parsed, "変数: 解析できる");
        Equal("g_a|g_b|g_command|g_pointer|g_values|g_enum|g_array|g_lambda|s_count", GlobalNames(m),
            "変数: 書き換えられる定義だけを数える(const・宣言・マクロ・型・関数内は数えない)");
        Equal("Function", Names(m), "変数: 初期化子の中のラムダは関数に数えない");

        var config = new GateConfig
        {
            Roots = ["."],
            IgnoreGlobalTypes = ["Command"],
            Rules = [new RuleConfig { Id = "globals", Limits = { ["*"] = 7 }, Advice = "減らす" }],
        };
        GateResult r = Gate.Evaluate(config, new BaselineFile(), [new ScannedFile("A.cpp", ".cpp", m)]);
        Check(r.Findings.Count == 1 && r.Findings[0].Value == 8, "変数: 登録用の型(ignoreGlobalTypes)は数えない(9 個のうち 1 個を除く)");
    }

    private static void Preprocessor()
    {
        FileMetrics m = Analyze("""
            #if ZEN_PLATFORM_WINDOWS
            void F(int32_t a) {
            #else
            void F() {
            #endif
            }
            #if 0
            } } }
            #else
            void G() {}
            #endif
            #define BLOCK(x) do { \
            	x; \
            } while (false)
            #define OPEN {
            """);
        Check(m.Parsed, "前処理: 解析できる(#else 側の括弧は数えない・#if 0 は読まない・#define の括弧は数えない)");
        Equal("F|G", Names(m), "前処理: 関数名");
    }

    private static void Unparsed()
    {
        Check(!Analyze("void F() {\n").Parsed, "閉じていない括弧は計測不能にする");
        Check(!Analyze("void F() {}\n}\n").Parsed, "余分な閉じ括弧は計測不能にする");
        Check(!Analyze("#if A\nvoid F() {}\n").Parsed, "#endif の無い #if は計測不能にする");
        FileMetrics m = Analyze("void F() {\n");
        Equal(0, m.Functions.Count + m.Globals.Count, "計測不能のとき関数・変数を出さない");
        Equal(1, m.Lines, "計測不能でも行数は出す");
    }

    private static void Globs()
    {
        Check(Scanner.GlobToRegex("Engine/Sources/*Tests/**").IsMatch("Engine/Sources/CoreTests/Private/A.cpp"), "glob: *Tests/** が当たる");
        Check(!Scanner.GlobToRegex("Engine/Sources/*Tests/**").IsMatch("Engine/Sources/Core/Private/A.cpp"), "glob: *Tests/** が当たらない");
        Check(Scanner.GlobToRegex("**/Generated/**").IsMatch("Engine/Sources/RhiTests/Shaders/Generated/A.h"), "glob: **/Generated/**");
        Check(Scanner.GlobToRegex("**/*.g.h").IsMatch("Engine/Sources/Renderer/Private/Passes/A.g.h"), "glob: **/*.g.h");
        Check(!Scanner.GlobToRegex("**/*.g.h").IsMatch("Engine/Sources/Renderer/Private/Passes/Ag.h"), "glob: `.` は文字どおり");
        Check(Scanner.GlobToRegex("Engine/Sources/Entry/Private/EngineLoop.cpp").IsMatch("Engine/Sources/Entry/Private/EngineLoop.cpp"), "glob: 完全一致");
    }

    private static GateConfig Config() => new()
    {
        Roots = ["Engine/Sources"],
        Rules =
        [
            new RuleConfig { Id = "file-lines", Limits = { [".h"] = 10, [".cpp"] = 20 }, Advice = "分ける" },
            new RuleConfig { Id = "function-lines", Limits = { ["*"] = 5 }, Advice = "割る" },
            new RuleConfig { Id = "unparsed", Limits = { ["*"] = 0 }, Advice = "直す" },
        ],
        Overrides =
        [
            new OverrideConfig { Paths = ["Engine/Sources/*Tests/**"], Limits = { ["function-lines"] = 50 }, Advice = { ["file-lines"] = "テストを分ける" } },
        ],
    };

    private static ScannedFile File(string path, int lines, int longestFunction = 0, bool parsed = true)
    {
        var m = new FileMetrics { Lines = lines, Parsed = parsed, ParseError = parsed ? null : "壊れている" };
        if (longestFunction > 0) m.Functions.Add(new FunctionInfo("F", 3, 3 + longestFunction - 1));
        return new ScannedFile(path, Path.GetExtension(path), m);
    }

    private static BaselineFile Baseline(params (string Path, string Rule, int Value)[] entries)
    {
        var b = new BaselineFile();
        foreach ((string path, string rule, int value) in entries)
        {
            if (!b.Files.TryGetValue(path, out SortedDictionary<string, int>? rules))
                b.Files[path] = rules = new SortedDictionary<string, int>(StringComparer.Ordinal);
            rules[rule] = value;
        }
        return b;
    }

    private static void GateRules()
    {
        GateConfig config = Config();

        GateResult r = Gate.Evaluate(config, new BaselineFile(), [File("Engine/Sources/A/A.h", 10), File("Engine/Sources/A/A.cpp", 20, 5)]);
        Equal(0, r.Findings.Count, "ゲート: 上限ちょうどは通す");

        r = Gate.Evaluate(config, new BaselineFile(), [File("Engine/Sources/A/A.h", 11), File("Engine/Sources/A/A.cpp", 20)]);
        Equal(1, r.Findings.Count, "ゲート: 拡張子ごとの上限(.h は 10、.cpp は 20)");
        Check(r.Findings.Count == 1 && r.Findings[0] is { Kind: FindingKind.New, RuleId: "file-lines", Value: 11, Limit: 10 }, "ゲート: 新規の違反の中身");

        BaselineFile baseline = Baseline(("Engine/Sources/A/A.cpp", "file-lines", 30));
        r = Gate.Evaluate(config, baseline, [File("Engine/Sources/A/A.cpp", 30)]);
        Equal(0, r.Findings.Count, "ゲート: 記録と同じ値は通す");
        Equal(1, r.Grandfathered, "ゲート: 記録済みの超過に数える");
        Equal(0, r.Tightenable, "ゲート: 同じ値は引き締め対象ではない");

        r = Gate.Evaluate(config, baseline, [File("Engine/Sources/A/A.cpp", 31)]);
        Check(r.Findings.Count == 1 && r.Findings[0] is { Kind: FindingKind.Grown, Recorded: 30, Value: 31 }, "ゲート: 記録から 1 行でも増えたら違反");

        r = Gate.Evaluate(config, baseline, [File("Engine/Sources/A/A.cpp", 25)]);
        Equal(0, r.Findings.Count, "ゲート: 記録より減ったら通す");
        Equal(1, r.Tightenable, "ゲート: 記録より減ったら引き締め対象");

        r = Gate.Evaluate(config, baseline, [File("Engine/Sources/A/A.cpp", 15)]);
        Equal(1, r.Tightenable, "ゲート: 上限内に戻ったら記録は不要(引き締め対象)");

        r = Gate.Evaluate(config, baseline, [File("Engine/Sources/B/B.cpp", 30)]);
        Equal(1, r.Findings.Count, "ゲート: 記録は別のパスに引き継がれない(大きいファイルを移動しても通らない)");
        Equal(1, r.Tightenable, "ゲート: 消えたファイルの記録は引き締め対象");

        r = Gate.Evaluate(config, new BaselineFile(), [File("Engine/Sources/A/A.cpp", 5, 6), File("Engine/Sources/ATests/T.cpp", 5, 50)]);
        Check(r.Findings.Count == 1 && r.Findings[0] is { RuleId: "function-lines", Path: "Engine/Sources/A/A.cpp", Line: 3 }, "ゲート: 関数の上限と、パスごとの上書き");

        r = Gate.Evaluate(config, new BaselineFile(), [File("Engine/Sources/ATests/T.cpp", 21)]);
        Check(r.Findings.Count == 1 && r.Findings[0].Advice == "テストを分ける", "ゲート: パスごとの案内文");

        r = Gate.Evaluate(config, new BaselineFile(), [File("Engine/Sources/A/A.cpp", 5, parsed: false)]);
        Check(r.Findings.Count == 1 && r.Findings[0].RuleId == "unparsed", "ゲート: 計測できないファイルを黙って通さない");
        Check(Gate.Format(r.Findings[0]).StartsWith("Engine/Sources/A/A.cpp:1: [unparsed] ", StringComparison.Ordinal), "ゲート: 報告の書式");
    }

    private static void Rebaseline()
    {
        GateConfig config = Config();
        BaselineFile old = Baseline(
            ("Engine/Sources/A/A.cpp", "file-lines", 30),
            ("Engine/Sources/B/B.cpp", "file-lines", 30),
            ("Engine/Sources/Gone/G.cpp", "file-lines", 99));
        List<ScannedFile> files =
        [
            File("Engine/Sources/A/A.cpp", 25),  // 減った
            File("Engine/Sources/B/B.cpp", 40),  // 増えた
            File("Engine/Sources/C/C.cpp", 50),  // 新しい超過
        ];
        GateResult current = Gate.Evaluate(config, old, files);

        var (strict, lowered, removed, raised, added) = Gate.Rebaseline(old, current, acceptIncrease: false);
        Equal(25, strict.Files["Engine/Sources/A/A.cpp"]["file-lines"], "更新: 減った値へ引き下げる");
        Equal(30, strict.Files["Engine/Sources/B/B.cpp"]["file-lines"], "更新: 既定では増やさない");
        Check(!strict.Files.ContainsKey("Engine/Sources/C/C.cpp"), "更新: 既定では新しい超過を記録しない");
        Check(!strict.Files.ContainsKey("Engine/Sources/Gone/G.cpp"), "更新: 消えたファイルの記録を消す");
        Equal((1, 1, 0, 0), (lowered, removed, raised, added), "更新: 件数(既定)");
        Equal(2, Gate.Evaluate(config, strict, files).Findings.Count, "更新: 既定の更新の後も違反は残る");

        var (loose, _, _, raised2, added2) = Gate.Rebaseline(old, current, acceptIncrease: true);
        Equal(40, loose.Files["Engine/Sources/B/B.cpp"]["file-lines"], "更新: --accept-increase で増加を記録");
        Equal(50, loose.Files["Engine/Sources/C/C.cpp"]["file-lines"], "更新: --accept-increase で新規を記録");
        Equal((1, 1), (raised2, added2), "更新: 件数(--accept-increase)");
        Equal(0, Gate.Evaluate(config, loose, files).Findings.Count, "更新: 記録した後は通る");
    }
}
