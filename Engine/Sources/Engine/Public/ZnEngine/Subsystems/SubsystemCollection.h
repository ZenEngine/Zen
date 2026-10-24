#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>

#include <concepts>
#include <deque>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace zen
{
	namespace subsystem_detail
	{
		/** サブシステムとして登録できる型 = 基底(TBase)派生 + ZEN_REFLECT_BODY(StaticTypeInfo)を持つ。 */
		template<class T, class TBase>
		concept ReflectedSubsystemOf = std::is_base_of_v<TBase, T>
			&& requires { { T::StaticTypeInfo() } -> std::same_as<const TypeInfo&>; };

		template<class TBase, class T>
		[[nodiscard]] const TypeInfo& SubsystemType() noexcept
		{
			static_assert(ReflectedSubsystemOf<T, TBase>,
				"T must derive from the subsystem base class and use ZEN_REFLECT_BODY");
			return T::StaticTypeInfo();
		}

		[[nodiscard]] inline StringView TypeNameOrUnknown(const TypeInfo* type) noexcept
		{
			return (type != nullptr && type->GetName() != nullptr)
				? StringView{ type->GetName() }
				: StringView{ u8"<unknown>" };
		}

		/** 初期化失敗を LastError と同時にログへも出す(実体は .cpp。テンプレから呼ぶ非テンプレ部)。 */
		ZNENGINE_API void LogInitializationError(StringView error);
	}

	/**
	* サブシステムの依存宣言。DeclareDependencies が Required/Optional を積む。
	* 同じ型の重複宣言は1件に統合される(Required が Optional に勝つ)。
	*/
	template<class TBase>
	class TSubsystemDependencyBuilder final
	{
	public:
		struct Dependency final
		{
			const TypeInfo* type{};
			bool required{};
		};

		template<class T>
		void Required()
		{
			Add(&subsystem_detail::SubsystemType<TBase, T>(), true);
		}

		template<class T>
		void Optional()
		{
			Add(&subsystem_detail::SubsystemType<TBase, T>(), false);
		}

		[[nodiscard]] const std::vector<Dependency>& Dependencies() const noexcept { return _dependencies; }

	private:
		void Add(const TypeInfo* type, bool required)
		{
			ZEN_ASSERT(type != nullptr);
			for (Dependency& dependency : _dependencies)
			{
				if (dependency.type == type)
				{
					dependency.required |= required; // Required + Optional の重複宣言は Required に統合
					return;
				}
			}
			_dependencies.push_back(Dependency{ type, required });
		}

		std::vector<Dependency> _dependencies;
	};

	/**
	* 型キー(TypeInfo)で登録するサブシステムの所有コンテナ(Engine / EditorEngine 共通実装)。
	*
	* ライフサイクル: Register(型の登録のみ) → Initialize(生成 + 依存順に初期化) → Deinitialize(逆順に終了 + 破棄)。
	* インスタンスは Initialize 成功中のみ存在する。Initialize が失敗(必須依存の欠落/循環)した場合は
	* 生成済みインスタンスを全て破棄するので、未初期化のサブシステムが Get から見えることはない。
	* 失敗理由は LastError とログの両方に出す。Deinitialize 後は再 Initialize 可能(作り直し)。
	*/
	template<class TOwner, class TBase>
	class TSubsystemCollection final
	{
	public:
		using DependencyBuilder = TSubsystemDependencyBuilder<TBase>;

		/** kindLabel はエラーメッセージ用の種別名(例 u8"engine subsystem")。静的リテラルを渡すこと。 */
		explicit TSubsystemCollection(TOwner& owner, StringView kindLabel) noexcept
			: _owner{ owner }
			, _kindLabel{ kindLabel }
		{
		}

		~TSubsystemCollection()
		{
			Deinitialize();
		}

		TSubsystemCollection(const TSubsystemCollection&) = delete;
		TSubsystemCollection& operator=(const TSubsystemCollection&) = delete;
		TSubsystemCollection(TSubsystemCollection&&) noexcept = delete;
		TSubsystemCollection& operator=(TSubsystemCollection&&) noexcept = delete;

		/**
		* サブシステム型を登録する。追加引数はそのまま T の ctor へ渡される(owner の後ろ):
		* `Register<MySubsystem>(world, renderSystem)` → `MySubsystem(TOwner&, World&, RenderSystem&)`。
		* 依存はサブシステムの ctor シグネチャに現れ、コンパイル時に検査される(サービスロケータを置かない)。
		* 参照引数は factory が参照のまま捕捉する = **長寿命サービスの参照を渡すこと**(一時オブジェクト不可。
		* Deinitialize→再 Initialize でも同じ引数で再生成される)。
		*/
		template<class T, class... Args>
		void Register(Args&&... args)
		{
			Register(&subsystem_detail::SubsystemType<TBase, T>(),
				Factory::CreateLambda(
					[tuple = std::tuple<Args...>(std::forward<Args>(args)...)](TOwner& owner) mutable
						-> std::unique_ptr<TBase>
					{
						return std::apply(
							[&owner](auto&... captured) { return std::make_unique<T>(owner, captured...); },
							tuple);
					}));
		}

		/**
		* 外部で生成済みのインスタンスを型キー TKey で登録する(具象型が別モジュール等で this の factory 経由
		* 生成できない場合。例: ScriptHost が生成する ScriptComponentSink)。factory は初回 Execute(Initialize)で
		* move する。TKey は TBase 派生であること。
		*/
		template<class TKey>
		void RegisterInstance(std::unique_ptr<TKey> instance)
		{
			ZEN_ASSERT(instance != nullptr);
			Register(&subsystem_detail::SubsystemType<TBase, TKey>(),
				Factory::CreateLambda(
					[captured = std::move(instance)](TOwner&) mutable -> std::unique_ptr<TBase>
					{ return std::move(captured); }));
		}

		template<class T>
		[[nodiscard]] bool IsRegistered() const
		{
			return Find(&subsystem_detail::SubsystemType<TBase, T>()) != nullptr;
		}

		template<class T>
		[[nodiscard]] T* Get()
		{
			return static_cast<T*>(GetInstance(&subsystem_detail::SubsystemType<TBase, T>()));
		}

		template<class T>
		[[nodiscard]] const T* Get() const
		{
			return static_cast<const T*>(GetInstance(&subsystem_detail::SubsystemType<TBase, T>()));
		}

		template<class T>
		[[nodiscard]] T& GetRequired()
		{
			T* subsystem{ Get<T>() };
			ZEN_ASSERT_MSG(subsystem != nullptr, u8"要求されたサブシステムが未登録か未初期化");
			return *subsystem;
		}

		template<class T>
		[[nodiscard]] const T& GetRequired() const
		{
			const T* subsystem{ Get<T>() };
			ZEN_ASSERT_MSG(subsystem != nullptr, u8"要求されたサブシステムが未登録か未初期化");
			return *subsystem;
		}

		/** 登録済みサブシステムを生成し、依存トポロジ順に初期化する。失敗時は false(理由は LastError)。 */
		[[nodiscard]] bool Initialize()
		{
			if (_initialized)
			{
				return true;
			}

			_lastError = String{};
			_initializedOrder.clear();

			// 1) 生成 + 依存宣言の収集(Initialize はまだ呼ばない)。
			for (Descriptor& descriptor : _descriptors)
			{
				descriptor.instance = descriptor.factory.Execute(_owner);
				DependencyBuilder builder{};
				descriptor.instance->DeclareDependencies(builder);
				descriptor.dependencies = builder.Dependencies();
			}

			// 2) 依存順を決定(失敗 = 必須依存の欠落 or 循環)。
			std::vector<size_t> order{};
			if (!BuildInitializationOrder(order))
			{
				DestroyInstances(); // 未初期化インスタンスを外へ見せない
				return false;
			}

			// 3) 依存順に初期化。
			for (const size_t index : order)
			{
				_descriptors[index].instance->Initialize(*this);
				_initializedOrder.push_back(index);
			}

			_initialized = true;
			return true;
		}

		/** 初期化の逆順に終了し、インスタンスを破棄する(登録情報は残る = 再 Initialize 可能)。 */
		void Deinitialize()
		{
			for (auto it{ _initializedOrder.rbegin() }; it != _initializedOrder.rend(); ++it)
			{
				_descriptors[*it].instance->Deinitialize();
			}
			_initializedOrder.clear();
			DestroyInstances();
			_initialized = false;
		}

		/**
		* play 開始を全サブシステムへ初期化順に通知する(physics/script 等の "実行" 開始)。
		* TBase が BeginPlay() を持つコレクションでのみ実体化される(EngineSubsystem 等・呼ばなければ未実体化)。
		* Initialize 済みが前提(未初期化では何もしない)。
		*/
		void BeginPlay()
		{
			ZEN_ASSERT_MSG(_initialized, u8"BeginPlay は Initialize 後に呼ぶこと");
			for (const size_t index : _initializedOrder)
			{
				_descriptors[index].instance->BeginPlay();
			}
		}

		/** play 停止を初期化の逆順に通知する(BeginPlay と対称)。 */
		void EndPlay()
		{
			for (auto it{ _initializedOrder.rbegin() }; it != _initializedOrder.rend(); ++it)
			{
				_descriptors[*it].instance->EndPlay();
			}
		}

		[[nodiscard]] bool IsInitialized() const noexcept { return _initialized; }
		[[nodiscard]] const String& LastError() const noexcept { return _lastError; }

	private:
		// 生成 factory。Register の追加引数(ctor 注入)を捕捉するため delegate(64B SBO・move-only)。
		using Factory = TDelegate<std::unique_ptr<TBase>(TOwner&)>;

		static constexpr size_t kInvalidIndex{ static_cast<size_t>(-1) };

		struct Descriptor final
		{
			const TypeInfo* type{};
			Factory factory{};
			std::unique_ptr<TBase> instance{};
			std::vector<typename DependencyBuilder::Dependency> dependencies{};
		};

		void Register(const TypeInfo* type, Factory&& factory)
		{
			ZEN_ASSERT_MSG(!_initialized, u8"初期化後にサブシステムは登録できない");
			ZEN_ASSERT(type != nullptr);
			ZEN_ASSERT(factory.IsBound());
			if (Find(type) != nullptr)
			{
				ZEN_ASSERT_MSG(false, u8"同じサブシステム型が二重登録された");
				return;
			}
			_descriptors.push_back(Descriptor{ type, std::move(factory) });
		}

		[[nodiscard]] TBase* GetInstance(const TypeInfo* type) const
		{
			const Descriptor* descriptor{ Find(type) };
			return descriptor != nullptr ? descriptor->instance.get() : nullptr;
		}

		[[nodiscard]] const Descriptor* Find(const TypeInfo* type) const
		{
			const size_t index{ FindIndex(type) };
			return index != kInvalidIndex ? &_descriptors[index] : nullptr;
		}

		[[nodiscard]] Descriptor* Find(const TypeInfo* type)
		{
			return const_cast<Descriptor*>(std::as_const(*this).Find(type));
		}

		[[nodiscard]] size_t FindIndex(const TypeInfo* type) const
		{
			for (size_t index{ 0 }; index < _descriptors.size(); ++index)
			{
				if (_descriptors[index].type == type)
				{
					return index;
				}
			}
			return kInvalidIndex;
		}

		void DestroyInstances()
		{
			// 生成の逆順に破棄する(依存先が先に消えないよう、初期化順と対称にする)。
			for (auto it{ _descriptors.rbegin() }; it != _descriptors.rend(); ++it)
			{
				it->instance.reset();
				it->dependencies.clear();
			}
		}

		[[nodiscard]] bool BuildInitializationOrder(std::vector<size_t>& outOrder)
		{
			const size_t count{ _descriptors.size() };
			std::vector<std::vector<size_t>> outgoing(count);
			std::vector<size_t> indegree(count, 0);

			for (size_t index{ 0 }; index < count; ++index)
			{
				for (const typename DependencyBuilder::Dependency& dependency : _descriptors[index].dependencies)
				{
					const size_t dependencyIndex{ FindIndex(dependency.type) };
					if (dependencyIndex == kInvalidIndex)
					{
						if (dependency.required)
						{
							String error{ u8"Missing required " };
							error += _kindLabel;
							error += u8" dependency: ";
							error += subsystem_detail::TypeNameOrUnknown(dependency.type);
							SetError(std::move(error));
							return false;
						}
						continue; // 任意依存の欠落は順序制約なし
					}

					if (dependencyIndex == index)
					{
						String error{ u8"Subsystem cannot depend on itself: " };
						error += subsystem_detail::TypeNameOrUnknown(_descriptors[index].type);
						SetError(std::move(error));
						return false;
					}

					outgoing[dependencyIndex].push_back(index);
					++indegree[index];
				}
			}

			// Kahn 法。ready を FIFO で回すので、順序制約のない同士は登録順が保たれる(決定的)。
			std::deque<size_t> ready{};
			for (size_t index{ 0 }; index < count; ++index)
			{
				if (indegree[index] == 0)
				{
					ready.push_back(index);
				}
			}

			outOrder.clear();
			outOrder.reserve(count);
			while (!ready.empty())
			{
				const size_t index{ ready.front() };
				ready.pop_front();
				outOrder.push_back(index);

				for (const size_t dependent : outgoing[index])
				{
					ZEN_ASSERT(indegree[dependent] > 0);
					--indegree[dependent];
					if (indegree[dependent] == 0)
					{
						ready.push_back(dependent);
					}
				}
			}

			if (outOrder.size() != count)
			{
				// 残ったノード = 循環の参加者(とその下流)。名前を列挙して原因を特定可能にする。
				String error{ u8"Subsystem dependency cycle detected: " };
				bool first{ true };
				for (size_t index{ 0 }; index < count; ++index)
				{
					if (indegree[index] > 0)
					{
						if (!first)
						{
							error += u8", ";
						}
						error += subsystem_detail::TypeNameOrUnknown(_descriptors[index].type);
						first = false;
					}
				}
				SetError(std::move(error));
				return false;
			}

			return true;
		}

		void SetError(String error)
		{
			subsystem_detail::LogInitializationError(error.ToView());
			_lastError = std::move(error);
		}

		TOwner& _owner;
		StringView _kindLabel; // エラーメッセージ用の種別名(静的リテラル前提)
		std::vector<Descriptor> _descriptors;
		std::vector<size_t> _initializedOrder;
		String _lastError;
		bool _initialized{ false };
	};
}
