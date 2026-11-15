#pragma once
#include <ZnCore/Misc/AssetTypeId.h> // AssetTypeId(ResourceRef の型制約)
#include <ZnCore/CoreApi.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Array.h> // TArray フィールドを Vector として reflect する(std::vector と両対応)
#include <ZnCore/Misc/EnumBitFlags.h>
#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>
#include <vector>

/**
* 最小のランタイムリフレクション。
*
* 最初のユースケースはタグ付きシリアライズ(ZnFileSystem/TaggedSerialization.h)。
* 将来のGC参照列挙・エディタプロパティ・Undoもこのメタデータの消費者として実装する
* (Serialize関数へ相乗りさせない)。
*
* 使い方:
*   // ヘッダ
*   struct PlayerData
*   {
*       int32_t health{};
*       String name{};
*       std::vector<Item> items{};
*
*       ZEN_REFLECT_BODY()
*   };
*
*   // cpp(通常はZenHeaderToolが自動生成する)
*   ZEN_BEGIN_REFLECT(PlayerData)
*       ZEN_REFLECT_SUPER(GameObject)
*       ZEN_REFLECT_FIELD(health)
*       ZEN_REFLECT_FIELD(name)
*       ZEN_REFLECT_FIELD(items)
*       ZEN_REFLECT_FUNCTION(TakeDamage)
*   ZEN_END_REFLECT(PlayerData)
*
* 対応フィールド型: bool / 整数 / 浮動小数 / enum / String / リフレクト済みstruct /
* それらのstd::vector(vectorの入れ子は未対応)。
*/
namespace zen
{
	class TypeInfo;
	struct Guid; // ZnCore/Misc/Guid.h(ResourceRef 代入フックの引数。宣言のみで足りる)

	enum class ReflectedKind : uint8_t
	{
		None = 0,
		Bool,
		Int8,
		UInt8,
		Int16,
		UInt16,
		Int32,
		UInt32,
		Int64,
		UInt64,
		Float,
		Double,
		String,
		Struct,
		Vector,
		Enum,
		/** アセット/リソース参照(値は対象アセットの Guid)。`resourceTypeId` に参照先の wire 型 ID を持つ。 */
		ResourceRef,
		/**
		* Entity への参照(`EntityHandle`)。実行時はハンドル、シリアライズの境界でだけ id になる
		* (変換 = `ObjectRefTranslator`。wire は entityId:u64)。
		*/
		EntityRef,
		/**
		* コンポーネントへの参照(`ComponentHandle` / `TComponentHandle<T>`)。wire は entityId:u64 + componentId:u64。
		* 型制約(`TComponentHandle<T>` の T)は `ReflectedTypeDesc::GetComponentRefType()`(型なしの `ComponentHandle` は nullptr)。
		*/
		ComponentRef,
	};

	/** `EntityRef` / `ComponentRef` の wire サイズ(ハンドルの sizeof とは無関係 = id の幅)。 */
	inline constexpr uint32_t kEntityRefWireSize{ 8 };
	inline constexpr uint32_t kComponentRefWireSize{ 16 };

	/**
	* プリミティブKindのバイトサイズ(String/Struct/Vectorは0)。
	* `EntityRef` / `ComponentRef` も **0**(= 生バイトで転送してはならない。ハンドルは World のセッション内でしか
	* 意味を持たないので、既定の「サイズぶん memcpy」経路に落ちたら値を落とす側へ倒す)。
	*/
	[[nodiscard]] constexpr uint32_t GetReflectedKindSize(ReflectedKind kind) noexcept
	{
		switch (kind)
		{
		case ReflectedKind::Bool:
		case ReflectedKind::Int8:
		case ReflectedKind::UInt8: return 1;
		case ReflectedKind::Int16:
		case ReflectedKind::UInt16: return 2;
		case ReflectedKind::Int32:
		case ReflectedKind::UInt32:
		case ReflectedKind::Float: return 4;
		case ReflectedKind::Int64:
		case ReflectedKind::UInt64:
		case ReflectedKind::Double: return 8;
		case ReflectedKind::ResourceRef: return 16; // 値=Guid(参照アセットの identity)
		default: return 0;
		}
	}

	/** フィールド名/型名のハッシュ(FNV-1a)。シリアライズのタグにも使うため、リネームは別フィールド扱いになる。 */
	[[nodiscard]] constexpr uint32_t HashReflectedName(const char8_t* name) noexcept
	{
		uint32_t hash{ 2166136261u };
		for (const char8_t* p{ name }; *p; ++p)
		{
			hash = (hash ^ static_cast<uint8_t>(*p)) * 16777619u;
		}
		return hash;
	}

	/**
	* 「この型は Entity への参照ハンドルである」という名乗り。ZnCore は `EntityHandle` を知らないので、
	* 定義側(ZnEngine の EntityHandle.h)が `true` へ特殊化する(`DescribeReflectedType` が EntityRef と分類する)。
	* コンポーネント参照は静的メンバ `kIsComponentRef` のダックタイプで検出する(資産への参照の `ResourceClass` と同じ流儀)。
	*/
	template<typename T>
	inline constexpr bool kIsReflectedEntityRef{ false };

	enum class ReflectedFieldFlags : uint32_t
	{
		None = 0,
		/** シリアライズしない(キャッシュ・非所有ポインタ等。PostLoadで再構築する)。 */
		Transient = 1 << 0,
		/** シーケンサー(カットシーン)でキーを打てる = 時間で変化させる想定の値。エディタのトラック候補に出す。 */
		Keyable = 1 << 1,
		/**
		* この bool は自分の行を持たず、これを EditCondition に指す値の行の左にチェックボックスとして埋め込まれる
		* (UE の InlineEditConditionToggle)。bool 以外には付けられない(ZenHeaderTool が検査)。
		*/
		InlineEditConditionToggle = 1 << 2,
		/**
		* 参照先テクスチャの全 mip を GPU で読む(ストリーミングのクランプを通らない。植生の密度マップ等)。cook が参照の
		* ImportMap 行へ使われ方(AssetRefUsage::FullMipResidency)として書き、ランタイムは依存解決の時点で全 mip の
		* 常駐要求を出す(バインドを待たない)。リソース参照(TResourcePtr)にだけ付けられる(ZenHeaderTool が検査)。
		*/
		FullMipResidency = 1 << 3,
		/**
		* 要素数と順序を持ち主が決める配列(マテリアルのスロット = メッシュのスロット)。Prefab の上書きは要素の位置(スロット番号)で
		* 記録する(上書きする側で要素を足し引き・並べ替えできないので、位置で識別してもずれない)。付いていない配列の上書きは丸ごと 1 つ
		* (Docs/Design/ContainerSerializationKnownIssues.md)。動的配列(TArray / std::vector)にだけ付けられる(ZenHeaderTool が検査)。
		*/
		FixedSlots = 1 << 4,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(ReflectedFieldFlags)

	/**
	* 値型の記述。**フィールド自身にも動的配列の要素にも同じ形を使う**(エディタ側スキーマの ZnTypeRef と同形)。
	* Struct/Enum のとき structType(Enum のときは指す TypeInfo が IsEnum())、
	* ResourceRef のとき resourceTypeId(参照先 Resource の kTypeId)/ ownsResource / resourceAssignFn が有効。
	* ComponentRef のとき structType = 参照先コンポーネントの型制約(GetComponentRefType()。型なしは nullptr)。
	*/
	struct ReflectedTypeDesc final
	{
		ReflectedKind kind{ ReflectedKind::None };
		const TypeInfo* structType{ nullptr };
		AssetTypeId resourceTypeId{};
		/**
		* ResourceRef が参照先を所有するか(= 参照カウントでピンするか)。cook はこれで ImportMap の
		* RefKind を決める(true=Hard: 親の Ready 閉包に入る / false=Soft: 入らないが依存には載る)。
		* 「何を指すか」(resourceTypeId)とは独立した性質なので別のフィールドで運ぶ。
		*/
		bool ownsResource{ false };
		/**
		* ResourceRef の型付き代入フック(実体は `TResourcePtr<T>::SetResourceIdInternal`)。参照ハンドルが所有
		* (参照カウント)を持つため、型消去した生 memcpy での書き込みは参照の解放漏れになる — 適用側
		* (シリアライザ/SceneSync applier)は必ずこのフック経由で identity を代入すること。
		* 同一 Guid は no-op(解決済みキャッシュを壊さない)。
		*/
		void (*resourceAssignFn)(void* ref, const Guid& id){ nullptr };
		/**
		* Bool が **ビットフィールド**(`bool name : 1`)のときの、格納バイト内のビットマスク(0 = 通常の bool)。
		* このとき field.offset は「そのビットを含む 1 バイト」の位置を指す。アドレスを bool* として読み書きすると
		* 同じバイトに同居する隣のフラグを壊すので、Bool の読み書きは必ず ReadReflectedBool / WriteReflectedBool を通すこと。
		* 配列要素(ReflectedField::element)では常に 0。
		*/
		uint8_t bitMask{ 0 };
		/** ComponentRef の型制約(`TComponentHandle<T>` の T。型なしの `ComponentHandle` / ComponentRef 以外は nullptr)。 */
		[[nodiscard]] const TypeInfo* GetComponentRefType() const noexcept
		{
			return kind == ReflectedKind::ComponentRef ? structType : nullptr;
		}
	};

	/** Bool の値を読む(通常の bool とビットフィールドの両対応。address = フィールドの先頭 = object + field.offset)。 */
	[[nodiscard]] inline bool ReadReflectedBool(const void* address, const ReflectedTypeDesc& type) noexcept
	{
		return type.bitMask != 0
			? (*static_cast<const uint8_t*>(address) & type.bitMask) != 0
			: *static_cast<const bool*>(address);
	}

	/** Bool の値を書く(ビットフィールドは自分のビットだけを変え、同じバイトの他のビットは保つ)。 */
	inline void WriteReflectedBool(void* address, const ReflectedTypeDesc& type, const bool value) noexcept
	{
		if (type.bitMask != 0)
		{
			uint8_t& storage{ *static_cast<uint8_t*>(address) };
			storage = static_cast<uint8_t>(value ? (storage | type.bitMask) : (storage & ~type.bitMask));
		}
		else
		{
			*static_cast<bool*>(address) = value;
		}
	}

	struct ReflectedField final
	{
		const char8_t* name{ nullptr };
		uint32_t fieldId{ 0 };
		uint32_t offset{ 0 };
		ReflectedFieldFlags flags{ ReflectedFieldFlags::None };

		/**
		* 読み互換 alias(ZNPROPERTY(Alias = 旧名) → ZEN_REFLECT_FIELD_ALIASES)。リネームの移行窓:
		* SchemaDump が schema.json へ流し、エディタ(C#)が旧名の保存データを現行名へ解決する。
		* C++ ランタイムは alias を参照しない(cooked のタグ付きバイナリは名前のハッシュ fieldId が鍵で無関係)。全アセット再保存後に外す。
		*/
		const char8_t* const* aliases{ nullptr };
		uint32_t aliasCount{ 0 };

		/**
		* 編集条件(ZNPROPERTY(EditCondition = 同じ型の bool フィールド名))。エディタがその bool でこのフィールドの編集可否を
		* 切り替える。nullptr = 条件なし。ランタイムは参照しない(SchemaDump が schema.json へ流すだけ)。
		*/
		const char8_t* editCondition{ nullptr };

		/**
		* エディタ向けの属性(ZNPROPERTY(ColorGradingMode = Gain) など)。キーと値を交互に並べた配列(editorMetaCount 組 = 2 倍の要素)。
		* ランタイムは参照しない(SchemaDump が schema.json の "meta" へ流すだけ)。
		*/
		const char8_t* const* editorMeta{ nullptr };
		uint32_t editorMetaCount{ 0 };

		/** フィールド自身の型。kind == Vector のときは element が要素型を記述する。 */
		ReflectedTypeDesc type{};

		// type.kind == Vector のときの要素型と、void* 越しに配列を操作するための関数(std::vector/TArray 両対応)。
		ReflectedTypeDesc element{};
		uint32_t elementSize{ 0 };
		void* (*vectorDataFn)(void* vector){ nullptr };
		size_t (*vectorSizeFn)(const void* vector){ nullptr };
		void (*vectorResizeFn)(void* vector, size_t newSize){ nullptr };

		/**
		* このフィールドへの「正しい書き込み口」= 型付き setter への型消去サンク(nullptr = setter 無し)。
		* ZenHeaderTool が宣言と同じヘッダから規約(`Set` + フィールド名)で自動的に紐づける
		* (ZNPROPERTY(Setter = 別名) で明示、ZNPROPERTY(NoSetter) で除外)。
		*
		* **持つことと通すことは別**: ここにあるのは「副作用込みで書くならこの関数」というメタデータで、
		* 実際に通すかどうかは書き手が決める。ライブ編集(シーケンサー / スクリプト / エディタの適用)は
		* 通す —— 型消去の書き手は offset しか知らないため、直書きでは MarkChanged 以外の副作用
		* (物理シェイプの再生成など)が丸ごと飛ぶ。ロード(タグ付きシリアライズ)は**通さない** ——
		* 構築途中のコンポーネントで副作用が走るため、直書き + 完了後の一括処理が正しい。
		*
		* `value` はフィールドの実型へのポインタ(サイズ・型は呼び出し側が保証する)。
		*/
		void (*setterFn)(void* object, const void* value){ nullptr };

		[[nodiscard]] bool HasSetter() const noexcept { return setterFn != nullptr; }

		[[nodiscard]] bool IsTransient() const noexcept
		{
			return EnumContainsFlags(flags, ReflectedFieldFlags::Transient);
		}

		[[nodiscard]] bool IsKeyable() const noexcept
		{
			return EnumContainsFlags(flags, ReflectedFieldFlags::Keyable);
		}

		[[nodiscard]] bool IsInlineEditConditionToggle() const noexcept
		{
			return EnumContainsFlags(flags, ReflectedFieldFlags::InlineEditConditionToggle);
		}

		[[nodiscard]] bool IsFullMipResidency() const noexcept
		{
			return EnumContainsFlags(flags, ReflectedFieldFlags::FullMipResidency);
		}
		[[nodiscard]] bool IsFixedSlots() const noexcept
		{
			return EnumContainsFlags(flags, ReflectedFieldFlags::FixedSlots);
		}
	};

	/** リフレクトされた enum の1エントリ。value は基底整数へ正規化(int64)。 */
	struct ReflectedEnumValue final
	{
		const char8_t* name{ nullptr };
		int64_t value{ 0 };
	};

	struct ReflectedParameter final
	{
		ReflectedKind kind{ ReflectedKind::None };
		const TypeInfo* structType{ nullptr };
	};

	/**
	* リフレクトされたメンバ関数。
	* invokerは型消去された普遍サンクで、VM・RPC・エディタはこれ1つで関数を呼べる。
	* args[i]は各引数(remove_cvref後の型)のインスタンスを指すこと。
	*/
	struct ReflectedFunction final
	{
		const char8_t* name{ nullptr };
		uint32_t functionId{ 0 };
		ReflectedKind returnKind{ ReflectedKind::None }; // None = void
		const TypeInfo* returnStructType{ nullptr };
		std::vector<ReflectedParameter> parameters{};
		void (*invoker)(void* object, void** args, void* returnValue){ nullptr };

		void Invoke(void* object, void** args = nullptr, void* returnValue = nullptr) const
		{
			invoker(object, args, returnValue);
		}
	};

	class TypeInfo final
	{
	public:
		TypeInfo(const char8_t* name, uint32_t size, uint32_t alignment)
			: _name{ name }
			, _typeId{ HashReflectedName(name) }
			, _size{ size }
			, _alignment{ alignment }
		{
		}

		[[nodiscard]] const char8_t* GetName() const noexcept { return _name; }
		[[nodiscard]] uint32_t GetTypeId() const noexcept { return _typeId; }
		[[nodiscard]] uint32_t GetSize() const noexcept { return _size; }
		[[nodiscard]] uint32_t GetAlignment() const noexcept { return _alignment; }
		[[nodiscard]] const TypeInfo* GetSuper() const noexcept { return _superType; }
		[[nodiscard]] const std::vector<ReflectedField>& GetFields() const noexcept { return _fields; }
		[[nodiscard]] const std::vector<ReflectedFunction>& GetFunctions() const noexcept { return _functions; }

		/**
		* この型が**直接**宣言した必須コンポーネント(ZNCLASS(RequireComponent = X) の X の typeId)。
		* 基底の宣言は含まない——収集側(Entity の追加入口)が GetSuper() チェーンを歩いて集約する。
		*/
		[[nodiscard]] const std::vector<uint32_t>& GetRequiredComponents() const noexcept { return _requiredComponents; }

		/**
		* この型が**直接** ZNCLASS(DisallowMultiple) を宣言したか。宣言した型 T について「同じ Entity に、T として読める
		* コンポーネント(T とその派生)は 1 個まで」。既定は複数可。判定は <see cref="FindDisallowMultipleRoot"/>。
		*/
		[[nodiscard]] bool DeclaresDisallowMultiple() const noexcept { return _disallowMultiple; }

		/** 自分〜基底チェーンで最初に DisallowMultiple を宣言している型(無ければ nullptr = 複数可)。 */
		[[nodiscard]] const TypeInfo* FindDisallowMultipleRoot() const noexcept
		{
			for (const TypeInfo* current{ this }; current != nullptr; current = current->GetSuper())
			{
				if (current->_disallowMultiple)
				{
					return current;
				}
			}
			return nullptr;
		}

		/** この型が enum か。true のとき GetUnderlyingKind()/GetEnumValues() が有効。 */
		[[nodiscard]] bool IsEnum() const noexcept { return _isEnum; }
		[[nodiscard]] ReflectedKind GetUnderlyingKind() const noexcept { return _underlyingKind; }
		[[nodiscard]] const std::vector<ReflectedEnumValue>& GetEnumValues() const noexcept { return _enumValues; }

		/**
		* this が type そのもの、またはその派生型なら true。
		* 注意: 名前に反して**自身を含む**(反射的: `A.IsChildOf(A)==true`)。クラス→クラスの判定。
		* インスタンス→クラスの判定は ZEN_REFLECT_BODY が生やす `obj->IsA<T>()` / `Cast<T>` を使う。
		*/
		[[nodiscard]] bool IsChildOf(const TypeInfo& type) const noexcept
		{
			for (const TypeInfo* current{ this }; current; current = current->_superType)
			{
				if (current == &type)
				{
					return true;
				}
			}
			return false;
		}

		/** この型が直接宣言したフィールドから検索する(基底は見ない)。 */
		[[nodiscard]] const ReflectedField* FindField(uint32_t fieldId) const noexcept
		{
			for (const ReflectedField& field : _fields)
			{
				if (field.fieldId == fieldId)
				{
					return &field;
				}
			}
			return nullptr;
		}

		/** 基底を含めて検索する。単一継承前提なのでオフセットはそのまま使える。 */
		[[nodiscard]] const ReflectedField* FindFieldInHierarchy(uint32_t fieldId) const noexcept
		{
			for (const TypeInfo* current{ this }; current; current = current->_superType)
			{
				if (const ReflectedField* field{ current->FindField(fieldId) })
				{
					return field;
				}
			}
			return nullptr;
		}

		[[nodiscard]] const ReflectedFunction* FindFunction(uint32_t functionId) const noexcept
		{
			for (const TypeInfo* current{ this }; current; current = current->_superType)
			{
				for (const ReflectedFunction& function : current->_functions)
				{
					if (function.functionId == functionId)
					{
						return &function;
					}
				}
			}
			return nullptr;
		}

		/** デフォルト構築可能ならtrue(構築先はGetSize/GetAlignmentを満たすメモリであること)。 */
		[[nodiscard]] bool CanConstruct() const noexcept { return _constructFn != nullptr; }
		void ConstructAt(void* memory) const { _constructFn(memory); }
		void DestructAt(void* memory) const { _destructFn(memory); }

		void AddField(ReflectedField&& field) { _fields.push_back(std::move(field)); }

		/** 直前に AddField したフィールドへ alias 表を付ける(生成コード専用。フィールドなしは no-op)。 */
		void SetLastFieldAliases(const char8_t* const* aliases, uint32_t aliasCount) noexcept
		{
			if (!_fields.empty())
			{
				_fields.back().aliases = aliases;
				_fields.back().aliasCount = aliasCount;
			}
		}

		/** 直前に AddField したフィールドへ setter サンクを付ける(生成コード専用。フィールドなしは no-op)。 */
		void SetLastFieldSetter(void (*setterFn)(void*, const void*)) noexcept
		{
			if (!_fields.empty())
			{
				_fields.back().setterFn = setterFn;
			}
		}

		/** 直前に AddField したフィールドへ編集条件(同じ型の bool フィールド名)を付ける(生成コード専用)。 */
		void SetLastFieldEditCondition(const char8_t* fieldName) noexcept
		{
			if (!_fields.empty())
			{
				_fields.back().editCondition = fieldName;
			}
		}

		/** 直前に AddField したフィールドへエディタ向けの属性(キーと値の交互の並び・pairCount 組)を付ける(生成コード専用)。 */
		void SetLastFieldEditorMeta(const char8_t* const* keyValues, uint32_t pairCount) noexcept
		{
			if (!_fields.empty())
			{
				_fields.back().editorMeta = keyValues;
				_fields.back().editorMetaCount = pairCount;
			}
		}

		void AddFunction(ReflectedFunction&& function) { _functions.push_back(std::move(function)); }
		void SetSuper(const TypeInfo* superType) noexcept { _superType = superType; }
		void SetOps(void (*constructFn)(void*), void (*destructFn)(void*)) noexcept
		{
			_constructFn = constructFn;
			_destructFn = destructFn;
		}
		void SetEnum(ReflectedKind underlyingKind) noexcept { _isEnum = true; _underlyingKind = underlyingKind; }
		void AddEnumValue(ReflectedEnumValue value) { _enumValues.push_back(value); }
		void AddRequiredComponent(uint32_t typeId) { _requiredComponents.push_back(typeId); }
		void SetDisallowMultiple() { _disallowMultiple = true; }
		void SetAddComponentMenu(const char8_t* menuPath) noexcept { _addComponentMenu = menuPath; }

		/**
		* ZNCLASS(AddComponentMenu = "カテゴリ/…/表示名")。エディタの「コンポーネントを追加」に出す型だけが持つ(opt-in)。
		* nullptr = 出さない(基底・内部用)。ランタイムは参照しない(SchemaDump が schema.json へ流す)。
		*/
		[[nodiscard]] const char8_t* GetAddComponentMenu() const noexcept { return _addComponentMenu; }

	private:
		const char8_t* _name;
		uint32_t _typeId;
		uint32_t _size;
		uint32_t _alignment;
		const TypeInfo* _superType{ nullptr };
		void (*_constructFn)(void*){ nullptr };
		void (*_destructFn)(void*){ nullptr };
		std::vector<ReflectedField> _fields{};
		std::vector<ReflectedFunction> _functions{};
		std::vector<uint32_t> _requiredComponents{}; // ZNCLASS(RequireComponent = X)。直接宣言分のみ
		bool _disallowMultiple{ false };             // ZNCLASS(DisallowMultiple)。直接宣言分のみ
		const char8_t* _addComponentMenu{ nullptr }; // ZNCLASS(AddComponentMenu = "…")。直接宣言分のみ(継承しない)
		bool _isEnum{ false };
		ReflectedKind _underlyingKind{ ReflectedKind::None };
		std::vector<ReflectedEnumValue> _enumValues{};
	};

	/**
	* 全リフレクト型のグローバルレジストリ。
	* ZEN_END_REFLECTの登録子により静的初期化時に登録される(main前・単一スレッド前提)。
	* 注意: 静的ライブラリ内の誰からも参照されない翻訳単位はリンカに落とされるため、
	* その型は登録されない。型を使う側のモジュールから参照があれば問題ない。
	*/
	class TypeRegistry final
	{
	public:
		// DLL境界で単一インスタンスにするため実体は .cpp(ヘッダinlineだとモジュールごとに別物になる)。
		static ZNCORE_API TypeRegistry& Get();

		void Register(const TypeInfo& typeInfo)
		{
			_types.push_back(&typeInfo);
		}

		[[nodiscard]] const TypeInfo* FindByTypeId(uint32_t typeId) const noexcept
		{
			for (const TypeInfo* type : _types)
			{
				if (type->GetTypeId() == typeId)
				{
					return type;
				}
			}
			return nullptr;
		}

		[[nodiscard]] const TypeInfo* FindByName(StringView name) const noexcept
		{
			for (const TypeInfo* type : _types)
			{
				if (name == type->GetName())
				{
					return type;
				}
			}
			return nullptr;
		}

		[[nodiscard]] const std::vector<const TypeInfo*>& GetAllTypes() const noexcept { return _types; }

	private:
		TypeRegistry() = default;
		std::vector<const TypeInfo*> _types{};
	};

	/** ZEN_END_REFLECTが置く静的登録子。StaticTypeInfo()の遅延構築を起動時に強制する。 */
	struct TypeRegistrar final
	{
		explicit TypeRegistrar(const TypeInfo& (*getTypeInfo)())
		{
			TypeRegistry::Get().Register(getTypeInfo());
		}
	};

	/** リフレクション登録済みの型(メンバ StaticTypeInfo を持つ)。 */
	template<typename T>
	concept ReflectedStruct = requires
	{
		{ T::StaticTypeInfo() } -> std::convertible_to<const TypeInfo&>;
	};

	/**
	* 非侵入リフレクションのカスタマイゼーションポイント(metareflect 方式)。
	* メンバ StaticTypeInfo を持てない/持ちたくない外部型(数学型など)の TypeInfo を返す。
	*
	* primary は「宣言のみ・定義なし」。各外部型は対応する .cpp で**明示的特殊化を定義**し、リンカが解決する。
	* この宣言は本ヘッダ(どこからでも include される)にあるため、利用側は対象の型ヘッダを include するだけで
	* よく、リフレクション宣言用の専用ヘッダを include する必要はない(constexpr フラグや可視性に依存しない)。
	* 特殊化が存在しない型を reflect しようとすると、未解決シンボルのリンクエラーで顕在化する
	* (黙って未対応に落ちることはない)。
	*/
	template<typename T>
	[[nodiscard]] const TypeInfo& GetExternalTypeInfo();

	/**
	* enum 用の非侵入リフレクション(GetExternalTypeInfo の双子)。primary は宣言のみ・定義なし。
	* ZEN_BEGIN_REFLECT_ENUM が .cpp で明示的特殊化を定義し、リンカが解決する。enum をフィールド/引数に
	* 使うと本関数経由で解決され、未 reflect の enum はリンクエラーで顕在化する(黙って整数に潰さない)。
	*/
	template<typename E>
	[[nodiscard]] const TypeInfo& GetEnumTypeInfo();

	namespace reflection_detail
	{
		template<typename T>
		struct TIsStdVector : std::false_type {};
		template<typename T, typename A>
		struct TIsStdVector<std::vector<T, A>> : std::true_type {};

		// TArray(ZnCore/Containers/Array.h)も Vector として reflect する(std::vector と並立中のため両対応)。
		template<typename T>
		struct TIsTArray : std::false_type {};
		template<typename T, typename A>
		struct TIsTArray<TArray<T, A>> : std::true_type {};

		/** reflection が Vector(動的配列)として扱うコンテナか。 */
		template<typename T>
		inline constexpr bool kIsReflectedArray{ TIsStdVector<T>::value || TIsTArray<T>::value };

		template<typename T>
		[[nodiscard]] constexpr ReflectedKind GetPrimitiveKind() noexcept
		{
			using Decayed = std::remove_cv_t<T>;
			if constexpr (std::is_enum_v<Decayed>)
			{
				return GetPrimitiveKind<std::underlying_type_t<Decayed>>();
			}
			else if constexpr (std::is_same_v<Decayed, bool>) { return ReflectedKind::Bool; }
			else if constexpr (std::is_same_v<Decayed, int8_t>) { return ReflectedKind::Int8; }
			else if constexpr (std::is_same_v<Decayed, uint8_t>) { return ReflectedKind::UInt8; }
			else if constexpr (std::is_same_v<Decayed, int16_t>) { return ReflectedKind::Int16; }
			else if constexpr (std::is_same_v<Decayed, uint16_t>) { return ReflectedKind::UInt16; }
			else if constexpr (std::is_same_v<Decayed, int32_t>) { return ReflectedKind::Int32; }
			else if constexpr (std::is_same_v<Decayed, uint32_t>) { return ReflectedKind::UInt32; }
			else if constexpr (std::is_same_v<Decayed, int64_t>) { return ReflectedKind::Int64; }
			else if constexpr (std::is_same_v<Decayed, uint64_t>) { return ReflectedKind::UInt64; }
			else if constexpr (std::is_same_v<Decayed, float>) { return ReflectedKind::Float; }
			else if constexpr (std::is_same_v<Decayed, double>) { return ReflectedKind::Double; }
			else { return ReflectedKind::None; }
		}

		/**
		* 値型 T を ReflectedTypeDesc へ分類する**単一の推論関数**。フィールド自身と動的配列の要素の両方が
		* これを使う(分類チェーンの重複を持たない)。動的配列そのものは対象外(呼び出し側が Vector として扱う)。
		*/
		template<typename T>
		[[nodiscard]] ReflectedTypeDesc DescribeReflectedType()
		{
			using Decayed = std::remove_cv_t<T>;
			static_assert(!kIsReflectedArray<Decayed>, "動的配列の入れ子は未対応");
			if constexpr (std::is_enum_v<Decayed>)
			{
				// enum は下位整数より先に判定(GetPrimitiveKind は enum を underlying に潰すため)。
				return ReflectedTypeDesc{ .kind = ReflectedKind::Enum, .structType = &GetEnumTypeInfo<Decayed>() };
			}
			else if constexpr (GetPrimitiveKind<Decayed>() != ReflectedKind::None)
			{
				return ReflectedTypeDesc{ .kind = GetPrimitiveKind<Decayed>() };
			}
			else if constexpr (std::is_same_v<Decayed, String>)
			{
				return ReflectedTypeDesc{ .kind = ReflectedKind::String };
			}
			else if constexpr (ReflectedStruct<Decayed>)
			{
				return ReflectedTypeDesc{ .kind = ReflectedKind::Struct, .structType = &Decayed::StaticTypeInfo() };
			}
			else if constexpr (kIsReflectedEntityRef<Decayed>)
			{
				return ReflectedTypeDesc{ .kind = ReflectedKind::EntityRef };
			}
			else if constexpr (requires { Decayed::kIsComponentRef; })
			{
				// ComponentHandle / TComponentHandle<T>。型制約は ComponentRefType()(型なし = nullptr)。
				// T が登録中の型自身(自己参照)や互いを指し合う型(相互参照)でも安全: StaticTypeInfo() は構築の途中で
				// 再入されると「器」をそのまま返す(ZEN_BEGIN_REFLECT)。
				// TComponentHandle<T> は T::StaticTypeInfo() を引くので、登録する翻訳単位で T が完全型であること。
				return ReflectedTypeDesc{ .kind = ReflectedKind::ComponentRef, .structType = Decayed::ComponentRefType() };
			}
			else if constexpr (requires { typename Decayed::ResourceClass; Decayed::kOwnsResource; })
			{
				// TResourcePtr<T> 等のアセット参照ハンドルをダックタイプで検出する: 型の別名 ResourceClass(指している資産の型)と
				// kOwnsResource を持つ型。ZnCore は TResourcePtr を直接知らずに「T 型アセットへの参照」と分類できる(レイヤリング維持)。
				// 参照先の wire 型 ID は、ハンドルの型ではなく資産の型から読む(ResourceClass::kTypeId)。ここで資産の型は完全型で、
				// 型 ID を宣言していること(前方宣言の型・基底の Resource を指すハンドルは、リフレクションに載せられない)。
				// 代入フックも同じダックタイプで具象型から生成する(所有ハンドルの参照解放は SetResourceIdInternal が行う)。
				return ReflectedTypeDesc{
					.kind = ReflectedKind::ResourceRef,
					.resourceTypeId = Decayed::ResourceClass::kTypeId,
					.ownsResource = Decayed::kOwnsResource,
					.resourceAssignFn = [](void* ref, const Guid& id) { static_cast<Decayed*>(ref)->SetResourceIdInternal(id); },
				};
			}
			else
			{
				// メンバ StaticTypeInfo を持たない型は外部リフレクションで解決(無ければリンクエラー)。
				return ReflectedTypeDesc{ .kind = ReflectedKind::Struct, .structType = &GetExternalTypeInfo<Decayed>() };
			}
		}

		/** 関数の引数・戻り値の型(参照・cv除去後)をReflectedParameterへ変換する。 */
		template<typename T>
		[[nodiscard]] ReflectedParameter MakeReflectedParameter()
		{
			using Decayed = std::remove_cvref_t<T>;
			if constexpr (std::is_enum_v<Decayed>)
			{
				// enum は下位整数より先に判定(GetPrimitiveKind は enum を underlying に潰すため)。
				return ReflectedParameter{ .kind = ReflectedKind::Enum, .structType = &GetEnumTypeInfo<Decayed>() };
			}
			else if constexpr (std::is_same_v<Decayed, String>)
			{
				return ReflectedParameter{ .kind = ReflectedKind::String };
			}
			else if constexpr (GetPrimitiveKind<Decayed>() != ReflectedKind::None)
			{
				return ReflectedParameter{ .kind = GetPrimitiveKind<Decayed>() };
			}
			else if constexpr (ReflectedStruct<Decayed>)
			{
				return ReflectedParameter{ .kind = ReflectedKind::Struct, .structType = &Decayed::StaticTypeInfo() };
			}
			else
			{
				// メンバ StaticTypeInfo を持たない型は外部リフレクションで解決(無ければリンクエラー)。
				return ReflectedParameter{ .kind = ReflectedKind::Struct, .structType = &GetExternalTypeInfo<Decayed>() };
			}
		}

		/** ビットフィールドの位置(オブジェクト先頭からのバイト位置 + そのバイト内のマスク)。 */
		struct BitFieldLocation final
		{
			uint32_t byteOffset{ 0 };
			uint8_t bitMask{ 0 };
		};

		/**
		* ビットフィールドは offsetof もアドレス取得もできないので、位置を実測する:
		* ゼロ埋めした T サイズの領域に対して `setTrue`(そのビットだけを立てる代入)を実行し、立ったビットを探す。
		* T は構築しない(抽象クラス・重いコンストラクタでも使えるように)。ビットフィールドへの代入は固定位置の
		* 格納単位の読み書きだけで、vtable や他のメンバには触れない。
		*/
		template<typename T, typename SetTrue>
		[[nodiscard]] BitFieldLocation LocateBitField(SetTrue setTrue)
		{
			const std::align_val_t alignment{ alignof(T) };
			unsigned char* const storage{ static_cast<unsigned char*>(::operator new(sizeof(T), alignment)) };
			for (size_t i{ 0 }; i < sizeof(T); ++i) { storage[i] = 0; }
			setTrue(*reinterpret_cast<T*>(storage));

			BitFieldLocation location{};
			uint32_t setBits{ 0 };
			for (size_t i{ 0 }; i < sizeof(T); ++i)
			{
				for (uint32_t bit{ 0 }; bit < 8; ++bit)
				{
					if ((storage[i] & (1u << bit)) != 0)
					{
						location.byteOffset = static_cast<uint32_t>(i);
						location.bitMask = static_cast<uint8_t>(1u << bit);
						++setBits;
					}
				}
			}
			::operator delete(storage, alignment);
			ZEN_CHECK(setBits == 1); // 幅 1 のビットフィールドではない(ZNPROPERTY が付けられるのは `bool name : 1` だけ)
			return location;
		}

		/** 型消去された普遍サンク。VM/RPC/エディタはこの1つのABIで任意の関数を呼べる。 */
		template<auto Method, typename Owner, typename Ret, typename... Params>
		struct TMethodInvoker
		{
			static void Invoke(void* object, void** args, void* returnValue)
			{
				(void)args;
				(void)returnValue;
				[&]<size_t... I>(std::index_sequence<I...>)
				{
					Owner* owner{ static_cast<Owner*>(object) };
					if constexpr (std::is_void_v<Ret>)
					{
						(owner->*Method)(*static_cast<std::remove_cvref_t<Params>*>(args[I])...);
					}
					else
					{
						*static_cast<std::remove_cvref_t<Ret>*>(returnValue) = (owner->*Method)(*static_cast<std::remove_cvref_t<Params>*>(args[I])...);
					}
				}(std::index_sequence_for<Params...>{});
			}
		};

		/** メンバ関数ポインタ型からシグネチャを展開してReflectedFunctionを構築する。 */
		template<auto Method, typename Owner, typename Ret, typename... Params>
		[[nodiscard]] ReflectedFunction MakeReflectedFunction(const char8_t* name, Ret(Owner::*)(Params...))
		{
			ReflectedFunction function{};
			function.name = name;
			function.functionId = HashReflectedName(name);
			if constexpr (!std::is_void_v<Ret>)
			{
				const ReflectedParameter returnParameter{ MakeReflectedParameter<Ret>() };
				function.returnKind = returnParameter.kind;
				function.returnStructType = returnParameter.structType;
			}
			(function.parameters.push_back(MakeReflectedParameter<Params>()), ...);
			function.invoker = &TMethodInvoker<Method, Owner, Ret, Params...>::Invoke;
			return function;
		}

		template<auto Method, typename Owner, typename Ret, typename... Params>
		[[nodiscard]] ReflectedFunction MakeReflectedFunction(const char8_t* name, Ret(Owner::*)(Params...) const)
		{
			ReflectedFunction function{};
			function.name = name;
			function.functionId = HashReflectedName(name);
			if constexpr (!std::is_void_v<Ret>)
			{
				const ReflectedParameter returnParameter{ MakeReflectedParameter<Ret>() };
				function.returnKind = returnParameter.kind;
				function.returnStructType = returnParameter.structType;
			}
			(function.parameters.push_back(MakeReflectedParameter<Params>()), ...);
			function.invoker = &TMethodInvoker<Method, const Owner, Ret, Params...>::Invoke;
			return function;
		}
	}

	class TypeInfoBuilder final
	{
	public:
		TypeInfoBuilder(const char8_t* name, uint32_t size, uint32_t alignment)
			: _info{ name, size, alignment }
		{
		}

		/** デフォルト構築/破棄(可能な場合のみ)を登録する。 */
		template<typename T>
		void SetOps()
		{
			if constexpr (std::is_default_constructible_v<T>)
			{
				_info.SetOps(
					[](void* memory) { new (memory) T(); },
					[](void* memory) { static_cast<T*>(memory)->~T(); });
			}
		}

		/** 基底がリフレクト済みならsuperとして登録する(単一継承前提)。 */
		template<typename TBase>
		void TrySetSuper()
		{
			if constexpr (ReflectedStruct<TBase>)
			{
				_info.SetSuper(&TBase::StaticTypeInfo());
			}
		}

		/** メンバ関数を登録する。シグネチャはコンパイラが推論し、型消去インボーカが生成される。 */
		template<auto Method>
		void AddFunction(const char8_t* name)
		{
			_info.AddFunction(reflection_detail::MakeReflectedFunction<Method>(name, Method));
		}

		/** enum の基底種別を設定する(ZEN_BEGIN_REFLECT_ENUM 用)。 */
		template<typename E>
		void SetEnumUnderlying()
		{
			_info.SetEnum(reflection_detail::GetPrimitiveKind<std::underlying_type_t<E>>());
		}

		/** enum の1エントリを登録する(ZEN_REFLECT_ENUM_VALUE 用)。 */
		void AddEnumValue(const char8_t* name, int64_t value)
		{
			_info.AddEnumValue(ReflectedEnumValue{ name, value });
		}

		/**
		* 必須コンポーネントを登録する(ZNCLASS(RequireComponent = X) → ZEN_REFLECT_REQUIRE)。
		* 名前は typeId(FNV-1a32)へ落として保持——解決(TypeRegistry 引き)は追加時=前方参照/
		* 別モジュール型でも宣言順に依存しない。
		*/
		void AddRequiredComponent(const char8_t* typeName)
		{
			_info.AddRequiredComponent(HashReflectedName(typeName));
		}

		/** ZNCLASS(DisallowMultiple) → ZEN_REFLECT_DISALLOW_MULTIPLE。 */
		void SetDisallowMultiple()
		{
			_info.SetDisallowMultiple();
		}

		/** ZNCLASS(AddComponentMenu = "…") → ZEN_REFLECT_ADD_COMPONENT_MENU。 */
		void SetAddComponentMenu(const char8_t* menuPath) noexcept
		{
			_info.SetAddComponentMenu(menuPath);
		}

		template<typename T>
		void AddField(const char8_t* name, uint32_t offset, T* typeTag, ReflectedFieldFlags flags = ReflectedFieldFlags::None)
		{
			(void)typeTag;
			ReflectedField field{};
			field.name = name;
			field.fieldId = HashReflectedName(name);
			field.offset = offset;
			field.flags = flags;

			using Decayed = std::remove_cv_t<T>;
			if constexpr (reflection_detail::kIsReflectedArray<Decayed>)
			{
				// 動的配列(std::vector/TArray)は Vector。要素型は単一の推論関数で分類する
				// (Struct/Enum/primitive/String に加え ResourceRef=TResourcePtr<T> 要素も表現できる)。
				using Element = typename Decayed::value_type;
				static_assert(!std::is_same_v<Element, bool>, "bool 要素の動的配列はリフレクション非対応");

				field.type.kind = ReflectedKind::Vector;
				field.element = reflection_detail::DescribeReflectedType<Element>();
				field.elementSize = sizeof(Element);
				if constexpr (reflection_detail::TIsStdVector<Decayed>::value)
				{
					field.vectorDataFn = [](void* vector) -> void* { return static_cast<Decayed*>(vector)->data(); };
					field.vectorSizeFn = [](const void* vector) -> size_t { return static_cast<const Decayed*>(vector)->size(); };
					field.vectorResizeFn = [](void* vector, size_t newSize) { static_cast<Decayed*>(vector)->resize(newSize); };
				}
				else
				{
					field.vectorDataFn = [](void* vector) -> void* { return static_cast<Decayed*>(vector)->GetData(); };
					field.vectorSizeFn = [](const void* vector) -> size_t { return static_cast<const Decayed*>(vector)->Num(); };
					field.vectorResizeFn = [](void* vector, size_t newSize) { static_cast<Decayed*>(vector)->Resize(newSize); };
				}
			}
			else
			{
				field.type = reflection_detail::DescribeReflectedType<Decayed>();
			}

			_info.AddField(std::move(field));
		}

		/**
		* ビットフィールドの bool(`bool name : 1`)を登録する(ZEN_REFLECT_BITFIELD 用)。kind は Bool、
		* offset は格納バイトの位置、type.bitMask がバイト内のビット。setter / alias は通常のフィールドと同じく後付けできる。
		*/
		void AddBitField(const char8_t* name, const reflection_detail::BitFieldLocation location,
			ReflectedFieldFlags flags = ReflectedFieldFlags::None)
		{
			ReflectedField field{};
			field.name = name;
			field.fieldId = HashReflectedName(name);
			field.offset = location.byteOffset;
			field.flags = flags;
			field.type.kind = ReflectedKind::Bool;
			field.type.bitMask = location.bitMask;
			_info.AddField(std::move(field));
		}

		/** 直前に AddField したフィールドの setter サンク(ZEN_REFLECT_FIELD_SETTER 用)。 */
		void SetLastFieldSetter(void (*setterFn)(void*, const void*)) noexcept
		{
			_info.SetLastFieldSetter(setterFn);
		}

		/** 直前に AddField したフィールドの読み互換 alias(ZEN_REFLECT_FIELD_ALIASES 用)。 */
		void SetLastFieldAliases(const char8_t* const* aliases, uint32_t aliasCount) noexcept
		{
			_info.SetLastFieldAliases(aliases, aliasCount);
		}

		/** 直前に AddField したフィールドの編集条件(ZEN_REFLECT_FIELD_EDIT_CONDITION 用)。 */
		void SetLastFieldEditCondition(const char8_t* fieldName) noexcept
		{
			_info.SetLastFieldEditCondition(fieldName);
		}

		/** 直前に AddField したフィールドのエディタ向けの属性(ZEN_REFLECT_FIELD_EDITOR_META 用)。 */
		void SetLastFieldEditorMeta(const char8_t* const* keyValues, uint32_t pairCount) noexcept
		{
			_info.SetLastFieldEditorMeta(keyValues, pairCount);
		}

		[[nodiscard]] TypeInfo Build() { return std::move(_info); }

	private:
		TypeInfo _info;
	};
}

/**
* ZenHeaderTool用のマーカー(コンパイル上は何もしない)。
* ZNCLASS()/ZNSTRUCT()を付けた型はツールが走査し、ZNPROPERTY(...)の付いたフィールドと
* ZNFUNCTION()の付いたメンバ関数の登録コード(<Module>.generated.cpp)を自動生成する。
* ZNENUM()は enum 用。属性はツールが既知リストと照合する(タイポは生成時エラー)。
* ビットフィールドは `bool name : 1` だけ ZNPROPERTY を付けられる(ZEN_REFLECT_BITFIELD で登録。offset = 格納バイト、
* ReflectedTypeDesc::bitMask = バイト内のビット)。
* 現在の属性: Transient(フィールドのみ)/ Keyable(フィールドのみ。シーケンサーのトラック候補)/
* InlineEditConditionToggle(bool フィールドのみ。EditCondition に指されたとき値の行へ埋め込むチェックボックスになる)/
* FullMipResidency(リソース参照のみ。参照先テクスチャの全 mip を GPU で読む = 依存解決時に全 mip の常駐要求を出す)/
* EditCondition = 同じ型の bool フィールド名(フィールドのみ。エディタの編集可否)/
* Setter = 関数名・NoSetter(フィールドのみ。setter 規約 `Set`+フィールド名 の明示指定と除外)/
* RequireComponent = TypeName(ZNCLASS のみ・複数可。
* コンポーネント追加時に不足していれば自動追加される——基底の宣言は派生へ継承)/
* Alias = 旧フィールド名(フィールドのみ・複数可。リネームの読み互換の移行窓 —— schema.json 経由で
* エディタが旧名の保存データを現行名へ解決する。書きは常に現行名。全アセット再保存後に外す)
*/
#define ZNCLASS(...)
#define ZNSTRUCT(...)
#define ZNENUM(...)
#define ZNPROPERTY(...)
#define ZNFUNCTION(...)

/**
* クラス/構造体の中に書く。宣言するもの:
*   - `StaticTypeInfo()`  : 静的な型情報(定義は cpp の ZEN_BEGIN_REFLECT)。
*   - `GetTypeInfo()`     : **動的型**。virtual で、派生の BODY 展開が自動 override
*                            するため基底ポインタ経由でも実型が返る。BODY を持つ型は多相になる点に注意
*                            (**BODY は多相 class 用**。POD 値型は external reflection = GetExternalTypeInfo を使う)。
*   - `IsA<T>()`          : インスタンス→クラス判定。
* 安全ダウンキャストは `ZnCore/Reflection/Cast.h` の `Cast<T>(obj)`。
* **DLL 公開クラスはAPI を付ける**(例: `class ZNENGINE_API TransformComponent`)。
* Cast<T>/GetTypeInfo は利用側モジュールへインライン展開され StaticTypeInfo を直接参照するため、
* export が無いと DLL 境界でリンクエラーになる(GENERATED_BODY と同じく本マクロは API を受け取らない)。
* public: を出す(名前空間直下のレジストラや非メンバの Host が &Type::StaticTypeInfo を参照できるように
* するため)。以降のメンバは public 既定になる。
*/
#define ZEN_REFLECT_BODY() \
	public: \
	[[nodiscard]] virtual const ::zen::TypeInfo& GetTypeInfo() const { return StaticTypeInfo(); } \
	template<typename TOther> [[nodiscard]] bool IsA() const { return GetTypeInfo().IsChildOf(TOther::StaticTypeInfo()); } \
	static const ::zen::TypeInfo& StaticTypeInfo();

/**
* 値型(POD/集成体)の中に書く侵入型リフレクション。ZEN_REFLECT_BODY との違いは **virtual を持たない**こと:
*   - vptr が入らない(サイズ・レイアウト・trivially copyable が保つ。GPU 構造体や頂点と混ぜられる)
*   - 集成体初期化・constexpr が壊れない(`UiColor{ 1, 0, 0, 1 }` がそのまま書ける)
* 動的型(GetTypeInfo)と IsA は持たない ── 値型に多相は要らないため。
* 継承階層を持つ多相クラスは ZEN_REFLECT_BODY を使うこと。
*
* 非侵入(GetExternalTypeInfo)は「その型がリフレクションに依存できない」場合の逃げ道
* (ZnCore の Vector3f/LinearColor 等)。リフレクションを使えるモジュールの値型はこちらを使う。
*/
#define ZEN_REFLECT_BODY_VALUE() \
	public: \
	static const ::zen::TypeInfo& StaticTypeInfo();

/** 識別子を文字列化し、UTF-8(char8_t)として扱う。リフレクション名はASCII識別子なのでreinterpretで安全。 */
#define ZEN_REFLECT_U8(x) reinterpret_cast<const char8_t*>(#x)

/**
* cppに書く。フィールド登録の開始。
*
* **型情報は「器」と「中身」の 2 段階で作る。** 器(名前・サイズ・アライン = 同一性。アドレスが型の identity)を先に置き、
* 中身(フィールド・関数・基底)は初回の StaticTypeInfo() が 1 回だけ構築して器へ入れる。構築の途中で StaticTypeInfo() が
* **再入**されたら(自分自身を指すフィールド / 互いを指し合う型 / 自分を要素に持つ動的配列)、構築は始めずに器をそのまま返す。
* = 「型情報を参照する」ことは「その型情報を完成させる」ことを待たない。参照を持つ側(structType 等)はポインタを控えるだけで、
* 中身は相手の構築が終わった時点で同じアドレスに入る。
*
* 1 つの static を構築ラムダで初期化する形(旧実装)は、この再入で初期化中の static を待ち続けて止まる。
*
* 注意:
*   - 構築の途中(= 静的初期化の間)に他の型の**中身**(GetFields() 等)を読むと、まだ空のことがある。登録コードが
*     控えてよいのはポインタ・名前・サイズまで。起動後(全 TypeRegistrar の実行後)は全型が完成している。
*   - 構築開始フラグは素の static(スレッド安全な guard を付けると再入で止まる)。TypeRegistrar が静的初期化の間に
*     構築を済ませる(main 前・DLL ロード中 = 単一スレッド)という TypeRegistry の前提に乗る。
*/
#define ZEN_BEGIN_REFLECT(Type) \
	const ::zen::TypeInfo& Type::StaticTypeInfo() \
	{ \
		using ReflectedType = Type; \
		static ::zen::TypeInfo s_typeInfo{ ZEN_REFLECT_U8(Type), sizeof(ReflectedType), alignof(ReflectedType) }; \
		static bool s_zenTypeInfoBuildStarted{ false }; \
		if (!s_zenTypeInfoBuildStarted) \
		{ \
			s_zenTypeInfoBuildStarted = true; \
			s_typeInfo = []() \
		{ \
			::zen::TypeInfoBuilder builder{ ZEN_REFLECT_U8(Type), sizeof(ReflectedType), alignof(ReflectedType) }; \
			builder.SetOps<ReflectedType>();

// ZenHeaderTool は class/struct を区別して出力する。TypeInfo は両者を区別しない(record 一本)ため別名にする。
#define ZEN_BEGIN_REFLECT_CLASS(Type) ZEN_BEGIN_REFLECT(Type)
#define ZEN_BEGIN_REFLECT_STRUCT(Type) ZEN_BEGIN_REFLECT(Type)

/** 基底型の登録(単一継承。基底がリフレクト済みの場合のみ有効になる)。 */
#define ZEN_REFLECT_SUPER(BaseType) \
			builder.TrySetSuper<BaseType>();

/** 必須コンポーネントの登録(ZNCLASS(RequireComponent = TypeName) から生成される)。 */
#define ZEN_REFLECT_REQUIRE(TypeName) \
			builder.AddRequiredComponent(ZEN_REFLECT_U8(TypeName));

/** 同じ Entity に 2 個以上付けられない型の宣言(ZNCLASS(DisallowMultiple) から生成される)。 */
/** ZNCLASS(AddComponentMenu = "カテゴリ/表示名") から生成される。 */
#define ZEN_REFLECT_ADD_COMPONENT_MENU(MenuPath) \
			builder.SetAddComponentMenu(MenuPath);

#define ZEN_REFLECT_DISALLOW_MULTIPLE() \
			builder.SetDisallowMultiple();

#define ZEN_REFLECT_FIELD(FieldName) \
			builder.AddField(ZEN_REFLECT_U8(FieldName), static_cast<uint32_t>(offsetof(ReflectedType, FieldName)), \
				static_cast<decltype(ReflectedType::FieldName)*>(nullptr));

#define ZEN_REFLECT_FIELD_FLAGS(FieldName, Flags) \
			builder.AddField(ZEN_REFLECT_U8(FieldName), static_cast<uint32_t>(offsetof(ReflectedType, FieldName)), \
				static_cast<decltype(ReflectedType::FieldName)*>(nullptr), (Flags));

/**
* ビットフィールドの bool(`bool FieldName : 1`)の登録。offsetof が使えないので位置は LocateBitField が実測する
* (ZenHeaderTool が宣言の `: 1` を見てこちらを出力する)。対応するのは **幅 1 の bool だけ**。
*/
#define ZEN_REFLECT_BITFIELD_FLAGS(FieldName, Flags) 			{ 				static_assert(std::is_same_v<decltype(ReflectedType::FieldName), bool>, "リフレクションできるビットフィールドは bool : 1 だけ"); 				builder.AddBitField(ZEN_REFLECT_U8(FieldName), 					::zen::reflection_detail::LocateBitField<ReflectedType>([](ReflectedType& object) { object.FieldName = true; }), (Flags)); 			}

#define ZEN_REFLECT_BITFIELD(FieldName) ZEN_REFLECT_BITFIELD_FLAGS(FieldName, ::zen::ReflectedFieldFlags::None)

/**
* 直前の ZEN_REFLECT_FIELD(_FLAGS) に「正しい書き込み口」を付ける(ZenHeaderTool が規約
* `Set` + フィールド名 で自動生成する)。サンクはフィールドの実型で setter を呼ぶので、
* 型が合わなければここでコンパイルエラーになる(ツールの文字列照合の二重の網)。
*/
#define ZEN_REFLECT_FIELD_SETTER(FieldName, SetterName) 			builder.SetLastFieldSetter([](void* object, const void* value) 			{ 				static_cast<ReflectedType*>(object)->SetterName( 					*static_cast<const decltype(ReflectedType::FieldName)*>(value)); 			});

/** 直前の ZEN_REFLECT_FIELD(_FLAGS) の編集条件(ZNPROPERTY(EditCondition = bool フィールド名) から生成される)。 */
#define ZEN_REFLECT_FIELD_EDIT_CONDITION(FieldName, ConditionName) \
			builder.SetLastFieldEditCondition(ConditionName);

/**
* 直前の ZEN_REFLECT_FIELD(_FLAGS) のエディタ向けの属性(ZNPROPERTY(ColorGradingMode = Gain) などから生成される)。
* 可変引数は u8 文字列リテラルのキーと値の交互の並び(例: ZEN_REFLECT_FIELD_EDITOR_META(gain, u8"ColorGradingMode", u8"Gain"))。
*/
#define ZEN_REFLECT_FIELD_EDITOR_META(FieldName, ...) \
			{ static const char8_t* const s_zenFieldEditorMeta_##FieldName[]{ __VA_ARGS__ }; \
			builder.SetLastFieldEditorMeta(s_zenFieldEditorMeta_##FieldName, \
				static_cast<uint32_t>(sizeof(s_zenFieldEditorMeta_##FieldName) / sizeof(s_zenFieldEditorMeta_##FieldName[0]) / 2)); }

/**
* 直前の ZEN_REFLECT_FIELD(_FLAGS) の読み互換 alias(ZNPROPERTY(Alias = 旧名) から生成される)。
* 可変引数は u8 文字列リテラル(例: ZEN_REFLECT_FIELD_ALIASES(_speed, u8"_oldSpeed"))。
*/
#define ZEN_REFLECT_FIELD_ALIASES(FieldName, ...) \
			{ static const char8_t* const s_zenFieldAliases_##FieldName[]{ __VA_ARGS__ }; \
			builder.SetLastFieldAliases(s_zenFieldAliases_##FieldName, \
				static_cast<uint32_t>(sizeof(s_zenFieldAliases_##FieldName) / sizeof(s_zenFieldAliases_##FieldName[0]))); }

#define ZEN_REFLECT_FUNCTION(FunctionName) \
			builder.AddFunction<&ReflectedType::FunctionName>(ZEN_REFLECT_U8(FunctionName));

/** 終了+TypeRegistryへの静的登録。Typeは単一識別子であること(名前空間は外側で開く)。 */
#define ZEN_END_REFLECT(Type) \
			return builder.Build(); \
		}(); \
		} \
		return s_typeInfo; \
	} \
	static const ::zen::TypeRegistrar s_zenTypeRegistrar_##Type{ &Type::StaticTypeInfo };

// 一意な識別子生成(enum レジストラ変数名用。型名が修飾名 ::ns::E だと ## できないため __LINE__ を使う)。
#define ZEN_PRIVATE_REFLECT_CONCAT_IMPL(a, b) a##b
#define ZEN_PRIVATE_REFLECT_CONCAT(a, b) ZEN_PRIVATE_REFLECT_CONCAT_IMPL(a, b)

/**
* cppに書く。enum のリフレクション開始(**グローバル名前空間で書くこと**)。
* enum はメンバ StaticTypeInfo を持てないため zen::GetEnumTypeInfo<E> を明示的特殊化する。任意名前空間の
* enum に対応するため修飾名で受ける(ZenHeaderTool もこの形で出力する)。
*   QualifiedEnumType … 完全修飾の enum 型(例 ::zen::EColor)
*   DisplayName       … リフレクション名に使う単一識別子(例 EColor)
*/
#define ZEN_BEGIN_REFLECT_ENUM_NAMED(QualifiedEnumType, DisplayName) \
	template<> \
	const ::zen::TypeInfo& zen::GetEnumTypeInfo<QualifiedEnumType>() \
	{ \
		using ReflectedEnum = QualifiedEnumType; \
		static const ::zen::TypeInfo s_typeInfo{ []() \
		{ \
			::zen::TypeInfoBuilder builder{ ZEN_REFLECT_U8(DisplayName), sizeof(QualifiedEnumType), alignof(QualifiedEnumType) }; \
			builder.SetEnumUnderlying<QualifiedEnumType>();

/** 単一名前空間/グローバルの enum 用の簡易版(修飾名と表示名が同じケース)。 */
#define ZEN_BEGIN_REFLECT_ENUM(EnumType) ZEN_BEGIN_REFLECT_ENUM_NAMED(EnumType, EnumType)

/** enum の1エントリを登録する。 */
#define ZEN_REFLECT_ENUM_VALUE(Value) \
			builder.AddEnumValue(ZEN_REFLECT_U8(Value), static_cast<int64_t>(ReflectedEnum::Value));

/** 終了+TypeRegistryへの静的登録。 */
#define ZEN_END_REFLECT_ENUM(QualifiedEnumType) \
			return builder.Build(); \
		}() }; \
		return s_typeInfo; \
	} \
	const ::zen::TypeRegistrar ZEN_PRIVATE_REFLECT_CONCAT(s_zenEnumRegistrar_, __LINE__){ &::zen::GetEnumTypeInfo<QualifiedEnumType> };
