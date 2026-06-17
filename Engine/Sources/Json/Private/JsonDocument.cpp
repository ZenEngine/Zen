#include <ZnJson/JsonDocument.h>

#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <rapidjson/document.h>
#include <rapidjson/error/en.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <string>

namespace zen
{
	namespace
	{
		[[nodiscard]] const rapidjson::Value* AsValue(const void* node) noexcept
		{
			return static_cast<const rapidjson::Value*>(node);
		}
	}

	bool JsonValue::IsObject() const noexcept { return _node && AsValue(_node)->IsObject(); }
	bool JsonValue::IsArray() const noexcept { return _node && AsValue(_node)->IsArray(); }
	bool JsonValue::IsString() const noexcept { return _node && AsValue(_node)->IsString(); }
	bool JsonValue::IsBool() const noexcept { return _node && AsValue(_node)->IsBool(); }
	bool JsonValue::IsNumber() const noexcept { return _node && AsValue(_node)->IsNumber(); }

	bool JsonValue::HasMember(StringView name) const noexcept
	{
		return Find(name).IsValid();
	}

	JsonValue JsonValue::Find(StringView name) const noexcept
	{
		if (!_node || !AsValue(_node)->IsObject())
		{
			return {};
		}
		// rapidjson::FindMember は null 終端の名前を要求するため一時バッファを作る。
		const std::string key{ AsChar(name.data()), name.size() };
		const rapidjson::Value& object{ *AsValue(_node) };
		const auto it{ object.FindMember(key.c_str()) };
		if (it == object.MemberEnd())
		{
			return {};
		}
		return JsonValue{ &it->value };
	}

	size_t JsonValue::Size() const noexcept
	{
		return (_node && AsValue(_node)->IsArray()) ? AsValue(_node)->Size() : 0;
	}

	JsonValue JsonValue::operator[](size_t index) const noexcept
	{
		if (!_node || !AsValue(_node)->IsArray() || index >= AsValue(_node)->Size())
		{
			return {};
		}
		return JsonValue{ &(*AsValue(_node))[static_cast<rapidjson::SizeType>(index)] };
	}

	StringView JsonValue::AsString() const noexcept
	{
		if (!_node || !AsValue(_node)->IsString())
		{
			return {};
		}
		const rapidjson::Value& value{ *AsValue(_node) };
		return StringView{ reinterpret_cast<const char8_t*>(value.GetString()), value.GetStringLength() };
	}

	bool JsonValue::AsBool(bool fallback) const noexcept
	{
		return (_node && AsValue(_node)->IsBool()) ? AsValue(_node)->GetBool() : fallback;
	}

	double JsonValue::AsDouble(double fallback) const noexcept
	{
		return (_node && AsValue(_node)->IsNumber()) ? AsValue(_node)->GetDouble() : fallback;
	}

	int64_t JsonValue::AsInt64(int64_t fallback) const noexcept
	{
		return (_node && AsValue(_node)->IsInt64()) ? AsValue(_node)->GetInt64() : fallback;
	}

	//----------------------------------------------------------------------
	// JsonDocument
	//----------------------------------------------------------------------

	class JsonDocument::Impl final
	{
	public:
		rapidjson::Document document{};
		String error{};
		size_t errorOffset{ 0 };
	};

	JsonDocument::JsonDocument() : _impl{ std::make_unique<Impl>() } {}
	JsonDocument::~JsonDocument() = default;
	JsonDocument::JsonDocument(JsonDocument&&) noexcept = default;
	JsonDocument& JsonDocument::operator=(JsonDocument&&) noexcept = default;

	bool JsonDocument::Parse(StringView json)
	{
		_impl->error = String{};
		_impl->errorOffset = 0;
		_impl->document.Parse(AsChar(json.data()), json.size());
		if (_impl->document.HasParseError())
		{
			_impl->error = AsUtf8(rapidjson::GetParseError_En(_impl->document.GetParseError()));
			_impl->errorOffset = _impl->document.GetErrorOffset();
			return false;
		}
		return true;
	}

	bool JsonDocument::HasError() const noexcept { return !_impl->error.IsEmpty(); }
	StringView JsonDocument::GetError() const noexcept { return _impl->error; }
	size_t JsonDocument::GetErrorOffset() const noexcept { return _impl->errorOffset; }

	JsonValue JsonDocument::Root() const noexcept
	{
		if (_impl->document.HasParseError())
		{
			return {};
		}
		return JsonValue{ &static_cast<const rapidjson::Value&>(_impl->document) };
	}
}
