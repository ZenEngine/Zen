#include <gtest/gtest.h>
#include <ZnMinimalCore/Encoding.h>
#include <ZnMinimalCore/String.h>
#include <vector>

// UTF-16からUTF-8への変換結果を比較するヘルパー
static void ExpectConvertToUtf8(const char16_t* src, const char8_t* expectedUtf8) {
    char8_t buf[256]{};
    int32_t ret = zen::Encoding::ConvertToUtf8(buf, sizeof(buf), src);
    ASSERT_GE(ret, 0) << "関数は失敗を返しました";
    ASSERT_STREQ(reinterpret_cast<const char*>(buf), reinterpret_cast<const char*>(expectedUtf8));
}

// EncodeUtf8テスト: 1バイト (ASCII)
TEST(EncodingTest, EncodeUtf8_SingleByte_Ascii) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 10;
    
    zen::Encoding::EncodeUtf8(0x41, iter, remaining); // 'A'
    ASSERT_EQ(output.size(), 1);
    EXPECT_EQ(output[0], 0x41);
    EXPECT_EQ(remaining, 9);
}

// EncodeUtf8テスト: 2バイト
TEST(EncodingTest, EncodeUtf8_TwoBytes) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 10;
    
    zen::Encoding::EncodeUtf8(0xA2, iter, remaining); // ¢ (U+00A2)
    ASSERT_EQ(output.size(), 2);
    EXPECT_EQ(output[0], 0xC2);
    EXPECT_EQ(output[1], 0xA2);
    EXPECT_EQ(remaining, 8);
}

// EncodeUtf8テスト: 3バイト
TEST(EncodingTest, EncodeUtf8_ThreeBytes) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 10;
    
    zen::Encoding::EncodeUtf8(0x3042, iter, remaining); // あ (U+3042)
    ASSERT_EQ(output.size(), 3);
    EXPECT_EQ(output[0], 0xE3);
    EXPECT_EQ(output[1], 0x81);
    EXPECT_EQ(output[2], 0x82);
    EXPECT_EQ(remaining, 7);
}

// EncodeUtf8テスト: 4バイト
TEST(EncodingTest, EncodeUtf8_FourBytes) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 10;
    
    zen::Encoding::EncodeUtf8(0x1F603, iter, remaining); // 😃 (U+1F603)
    ASSERT_EQ(output.size(), 4);
    EXPECT_EQ(output[0], 0xF0);
    EXPECT_EQ(output[1], 0x9F);
    EXPECT_EQ(output[2], 0x98);
    EXPECT_EQ(output[3], 0x83);
    EXPECT_EQ(remaining, 6);
}

// EncodeUtf8テスト: バッファ不足 (1バイト必要だが0)
TEST(EncodingTest, EncodeUtf8_InsufficientBuffer_OneByte) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 0;
    
    zen::Encoding::EncodeUtf8(0x41, iter, remaining);
    EXPECT_EQ(output.size(), 0);
    EXPECT_EQ(remaining, 0);
}

// EncodeUtf8テスト: バッファ不足 (2バイト必要だが1)
TEST(EncodingTest, EncodeUtf8_InsufficientBuffer_TwoBytes) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 1;
    
    zen::Encoding::EncodeUtf8(0xA2, iter, remaining);
    EXPECT_EQ(output.size(), 0);
    EXPECT_EQ(remaining, 1);
}

// EncodeUtf8テスト: バッファ不足 (3バイト必要だが2)
TEST(EncodingTest, EncodeUtf8_InsufficientBuffer_ThreeBytes) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 2;
    
    zen::Encoding::EncodeUtf8(0x3042, iter, remaining);
    EXPECT_EQ(output.size(), 0);
    EXPECT_EQ(remaining, 2);
}

// EncodeUtf8テスト: バッファ不足 (4バイト必要だが3)
TEST(EncodingTest, EncodeUtf8_InsufficientBuffer_FourBytes) 
{
    std::vector<char8_t> output;
    auto iter = std::back_inserter(output);
    int32_t remaining = 3;
    
    zen::Encoding::EncodeUtf8(0x1F603, iter, remaining);
    EXPECT_EQ(output.size(), 0);
    EXPECT_EQ(remaining, 3);
}

TEST(EncodingTest, ConvertToUTF8_BasicAscii) 
{
    const char16_t src[] = u"abc123";
    ExpectConvertToUtf8(src, u8"abc123");
}

TEST(EncodingTest, ConvertToUTF8_JapaneseChar) 
{
    const char16_t src[] = u"あいう"; // UTF-8: E3 81 82 E3 81 84 E3 81 86
    ExpectConvertToUtf8(src, u8"あいう");
}

TEST(EncodingTest, ConvertToUTF8_Emoji) 
{
    const char16_t src[] = { 0xD83D, 0xDE03, 0 }; // 😃 = U+1F603 (サロゲートペア)
    ExpectConvertToUtf8(src, u8"😃");
}

TEST(EncodingTest, ConvertToUTF8_EmptyString) 
{
    const char16_t src[] = u"";
    ExpectConvertToUtf8(src, u8"");
}

TEST(EncodingTest, ConvertToUTF8_BufferTooSmall) 
{
    const char16_t src[] = u"abcd";
    char8_t buf[2] = {};
    int32_t ret = zen::Encoding::ConvertToUtf8(buf, sizeof(buf), src);
    ASSERT_EQ(ret, -1) ;
}

// ConvertToUtf8テスト: 2バイト文字
TEST(EncodingTest, ConvertToUTF8_TwoByteChar) 
{
    const char16_t src[] = { 0xA2, 0 }; // ¢
    ExpectConvertToUtf8(src, u8"¢");
}

// ConvertToUtf8テスト: 孤立した下位サロゲート
TEST(EncodingTest, ConvertToUtf8_LoneLowSurrogate)
{
    const char16_t input[] = { u'A', 0xDC00, u'B', 0 }; // DC00: 下位サロゲート
    char8_t output[32] = {};
    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
    
    ASSERT_GE(result, 0);
    // 'A' + 置換文字(U+FFFD = 0xEF 0xBF 0xBD) + 'B'
    EXPECT_EQ(output[0], 'A');
    EXPECT_EQ(output[1], 0xEF);
    EXPECT_EQ(output[2], 0xBF);
    EXPECT_EQ(output[3], 0xBD);
    EXPECT_EQ(output[4], 'B');
    EXPECT_EQ(output[5], 0);
}

// ConvertToUtf8テスト: 孤立した上位サロゲート (末尾)
TEST(EncodingTest, ConvertToUtf8_LoneHighSurrogateAtEnd)
{
    const char16_t input[] = { u'A', 0xD800, 0 }; // D800: 上位サロゲート
    char8_t output[32] = {};
    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
    
    EXPECT_EQ(result, -1); // null終端に達したため失敗
}

// ConvertToUtf8テスト: 孤立した上位サロゲート (中間)
TEST(EncodingTest, ConvertToUtf8_LoneHighSurrogateInMiddle)
{
    const char16_t input[] = { u'A', 0xD800, u'B', 0 }; // D800: 上位サロゲート, 次がサロゲートでない
    char8_t output[32] = {};
    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
    
    ASSERT_GE(result, 0);
    // 'A' + 置換文字(U+FFFD = 0xEF 0xBF 0xBD) + 'B'
    EXPECT_EQ(output[0], 'A');
    EXPECT_EQ(output[1], 0xEF);
    EXPECT_EQ(output[2], 0xBF);
    EXPECT_EQ(output[3], 0xBD);
    EXPECT_EQ(output[4], 'B');
    EXPECT_EQ(output[5], 0);
}

// ConvertToUtf8テスト: 混合文字列
TEST(EncodingTest, ConvertToUtf8_MixedContent)
{
    // ASCII + 2バイト + 3バイト + 4バイト(サロゲートペア)
    const char16_t input[] = { u'H', u'e', u'l', u'l', u'o', 0xA2, 0x3042, 0xD83D, 0xDE03, 0 };
    char8_t output[32] = {};
    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
    
    ASSERT_GE(result, 0);
    // "Hello¢あ😃"
    EXPECT_STREQ(reinterpret_cast<const char*>(output), reinterpret_cast<const char*>(u8"Hello¢あ😃"));
}

// ConvertToUtf8テスト: バッファサイズ境界 (置換文字用の3バイトが不足)
TEST(EncodingTest, ConvertToUtf8_InsufficientBufferForReplacement)
{
    const char16_t input[] = { 0xDC00, 0 }; // 下位サロゲートのみ、置換文字が必要
    char8_t output[2] = {}; // 置換文字には3バイト必要だが2バイトしかない
    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
    
    EXPECT_EQ(result, -1); // バッファ不足
}