#pragma once
#include <string>
#include <string_view>

namespace zen
{
	// エンジン全体で使う文字列型。エンコーディングはUTF-8を前提とする。
	// @TODO: 必要になったら独自実装に置き換える(SSOサイズ調整・アロケータ対応など)。
	// 置き換えやすいよう、利用側はstd::stringではなく必ずこのエイリアスを使うこと。
	using String = std::string;
	using StringView = std::string_view;
}
