#include <gtest/gtest.h>
#include <ZnMinimalCore/Encoding.h>
#include <ZnMinimalCore/String.h>

// UTF-16からUTF-8への変換結果を比較するヘルパー
static void ExpectConvertToUtf8(const char16_t* src, const char8_t* expectedUtf8) {
    char8_t buf[256]{};
    int32_t ret = zen::Encoding::ConvertToUtf8(buf, sizeof(buf), src);
    ASSERT_GE(ret, 0) << "関数は失敗を返しました";
    ASSERT_STREQ(reinterpret_cast<const char*>(buf), reinterpret_cast<const char*>(expectedUtf8));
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

//TEST(ConvertToUtf8Test, LoneLowSurrogate)
//{
//    char16_t input[] = { 'A', 0xDC00, 'B', 0 }; // DC00: 下位サロゲート
//    char8_t output[32] = {};
//    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
//
//    EXPECT_EQ(result, -1);
//}
//
//TEST(ConvertToUtf8Test, LoneHighSurrogate)
//{
//    char16_t input[] = { 'A',0xD800, 'B', 'C', 0 }; // D800: 上位サロゲート
//    char8_t output[32] = {};
//    int32_t result = zen::Encoding::ConvertToUtf8(output, sizeof(output), input);
//
//    EXPECT_LT(result, -1);
//}