#include <ZnEditorRuntime/EditorMessageDispatcher.h>
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Path.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h>
#include <ZnEditorRuntime/PreviewViewportSession.h>
#include "AnimationPreviewController.h" // AnimPreviewDocumentInfo(document 返送の素材)
#include <ZnMeshCook/SkinnedMesh.h>     // SkeletonData / AnimClipData(document の中身)
#include <ZnEditorRuntime/EditorLinkMessages.h>              // MeshPreviewCollisionMsg(ZPRB 宣言)
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResEffect.h>
#include "EffectPreviewController.h" // EffectPreviewStatsInfo
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResUiLayout.h>
#include "UiLayoutPreviewController.h" // UiLayoutPreviewEvent
#include <ZnRenderCore/RenderViewSettings.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Paths.h> // Path.h(PathOps)込み
#include <ZnCore/Strings/StringParse.h> // TryParse(コンソール引数パースの正典)

#include <cstring>
#include <filesystem> // asset.registerdir(スタンドアロンデバッグ)のディレクトリ列挙
#include <fstream>    // preview.uilayoutfile
#include <iterator>
#include <string>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPreviewSession, Info, All);

		// コンソールコマンド(静的登録)からアクティブなサブシステムへ届けるための橋。
		// Initialize/Deinitialize で張り替える(プロセスにエディタエンジンは 1 個)。
		PreviewSessionSubsystem* g_activePreviewSubsystem{ nullptr };
		String g_uiLayoutFileSelection{};	// preview.uilayoutfile の選択パス(省略時 = 選択なし)

		// 数値パースは正典 TryParse(ZnCore/Strings/StringParse.h)。Guid は hex 2 分割で受ける。
		[[nodiscard]] bool ParseHexU64(StringView text, uint64_t& outValue)
		{
			return TryParse(text, outValue, 16);
		}

		[[nodiscard]] bool ParseI32(StringView text, int32_t& outValue)
		{
			return TryParse(text, outValue);
		}

		[[nodiscard]] bool ParseF32(StringView text, float& outValue)
		{
			return TryParse(text, outValue);
		}

		// `<cmd> <value> | <cmd> <sessionHex> <value>` の float 版共通パース(環境表示設定 4 コマンド)。
		[[nodiscard]] bool ParseSessionFloat(Span<const StringView> args, uint64_t& sessionId, float& value)
		{
			sessionId = 0;
			return args.size() == 1 ? ParseF32(args[0], value)
				: (args.size() >= 2 && ParseHexU64(args[0], sessionId) && ParseF32(args[1], value));
		}

		zen::ConsoleCommand g_cmdPreviewOpen{
			u8"preview.open",
			u8"アセットプレビュー窓を開く(スタンドアロンデバッグ用。エディタは型付き要求を使う)",
			[](Span<const StringView>)
			{
				if (g_activePreviewSubsystem != nullptr)
				{
					(void)g_activePreviewSubsystem->Open(PreviewRequest{});
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewClose{
			u8"preview.close",
			u8"アセットプレビュー窓を閉じる(非表示。窓/スワップチェーンはプールへ返す)",
			[](Span<const StringView>)
			{
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->Close(PreviewSessionId{ 0 }); // コンソール既定窓
				}
			}
		};

		zen::ConsoleCommand g_cmdAssetRegisterFile{
			u8"asset.registerfile",
			u8"アセットファイルをヘッダ Guid でパス登録する(スタンドアロンデバッグ用。表示はしない。"
			u8"パスは空白なしの絶対パス)。 asset.registerfile <absolute-path>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[asset.registerfile] 引数不足。 asset.registerfile <absolute-path>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestRegisterAssetFile(args[0]);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewMeshFile{
			u8"preview.meshfile",
			u8"cooked StaticMesh(.znasset)を直接プレビュー表示する(スタンドアロンデバッグ用。"
			u8"パスは空白なしの絶対パス)。 preview.meshfile <absolute-path>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.meshfile] 引数不足。 preview.meshfile <absolute-path>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestOpenMeshFile(args[0]);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewPrefabFile{
			u8"preview.prefabfile",
			u8"cooked Prefab(.znasset)を直接プレビュー表示する(スタンドアロンデバッグ用。参照メッシュ等は "
			u8"asset.registerfile/asset.registerdir で事前登録。パスは空白なしの絶対パス)。 preview.prefabfile <absolute-path>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.prefabfile] 引数不足。 preview.prefabfile <absolute-path>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestOpenPrefabFile(args[0]);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEffectFile{
			u8"preview.effectfile",
			u8"cooked Effect(.znasset)を直接プレビュー表示する(スタンドアロンデバッグ用。パスは空白なしの絶対パス)。"
			u8" preview.effectfile <absolute-path>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.effectfile] 引数不足。 preview.effectfile <absolute-path>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestOpenEffectFile(args[0]);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewUiLayoutFile{
			u8"preview.uilayoutfile",
			u8"UI レイアウトのマークアップ(JSON)を、エディタのライブプレビューと同じ経路で表示する(スタンドアロン検証用。"
			u8"パスは空白なしの絶対パス)。 preview.uilayoutfile <absolute-path> [selectedPath]",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.uilayoutfile] 引数不足。 preview.uilayoutfile <absolute-path>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_uiLayoutFileSelection = args.size() > 1 ? String{ args[1] } : String{ u8"-" };
					g_activePreviewSubsystem->RequestOpenUiLayoutFile(args[0]);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEffectState{
			u8"preview.effectstate",
			u8"Effect プレビューの状態(session 0)。 preview.effectstate <restartSeq> <loop 0|1> <floor 0|1> [move 0|1] [paused 0|1] [hiddenPartsBits]",
			[](Span<const StringView> args)
			{
				int32_t seq{ 0 };
				int32_t loop{ 1 };
				int32_t floor{ 1 };
				int32_t move{ 0 };
				int32_t paused{ 0 };
				if (args.size() < 3 || !ParseI32(args[0], seq) || !ParseI32(args[1], loop) || !ParseI32(args[2], floor))
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.effectstate] 引数不足。 preview.effectstate <restartSeq> <loop> <floor> [move]");
					return;
				}
				if (args.size() >= 4)
				{
					(void)ParseI32(args[3], move);
				}
				if (args.size() >= 5)
				{
					(void)ParseI32(args[4], paused);
				}
				int32_t hiddenBits{ 0 };
				if (args.size() >= 6)
				{
					(void)ParseI32(args[5], hiddenBits); // bit i = Part i を隠す(スタンドアロン検証用)
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					EffectPreviewState state{};
					state.restartSeq = static_cast<uint32_t>(seq);
					state.loop = loop != 0;
					state.floor = floor != 0;
					state.move = move != 0;
					state.paused = paused != 0;
					for (int32_t bit = 0; bit < 32 && (hiddenBits >> bit) != 0; ++bit)
					{
						state.hiddenParts.push_back(static_cast<uint8_t>((hiddenBits >> bit) & 1));
					}
					g_activePreviewSubsystem->RequestEffectState(0, state);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEffectSnapshot{
			u8"preview.effectsnapshot",
			u8"Effect プレビューの粒を読み戻して要約をログへ出す(session 0。スタンドアロン検証用。エディタには IPC で届く)",
			[](Span<const StringView>)
			{
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEffectSnapshot(0);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEffectStats{
			u8"preview.effectstats",
			u8"Effect プレビューの指標をログへ出す(スタンドアロン検証用。エディタには IPC で届く)。 preview.effectstats <0|1>",
			[](Span<const StringView> args)
			{
				int32_t enabled{ 1 };
				if (args.size() >= 1)
				{
					(void)ParseI32(args[0], enabled);
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->SetLogEffectStats(enabled != 0);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewScreenshot{
			u8"preview.screenshot",
			u8"プレビュー窓(session 0)のスクリーンショットを PNG で保存する。 preview.screenshot <name>",
			[](Span<const StringView> args)
			{
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestScreenshot(0, args.size() > 0 ? args[0] : StringView{});
				}
			}
		};

		zen::ConsoleCommand g_cmdAssetRegisterDir{
			u8"asset.registerdir",
			u8"ディレクトリ内の全 .znasset をヘッダ Guid でパス登録する(スタンドアロンデバッグ用。"
			u8"パスは空白なしの絶対パス)。 asset.registerdir <absolute-dir>",
			[](Span<const StringView> args)
			{
				if (args.size() < 1)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[asset.registerdir] 引数不足。 asset.registerdir <absolute-dir>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestRegisterAssetDirectory(args[0]);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewMesh{
			u8"preview.mesh",
			u8"StaticMesh をプレビュー表示する。 preview.mesh <guidLow-hex> <guidHigh-hex>",
			[](Span<const StringView> args)
			{
				uint64_t low{ 0 };
				uint64_t high{ 0 };
				if (args.size() < 2 || !ParseHexU64(args[0], low) || !ParseHexU64(args[1], high))
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.mesh] 引数不足。 preview.mesh <guidLow-hex> <guidHigh-hex>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					(void)g_activePreviewSubsystem->Open(PreviewRequest{ .assetGuid = Guid{ low, high } });
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewViewMode{
			u8"preview.viewmode",
			u8"プレビュー viewport の表示モード(ViewMode 値: 0=Lit 1=Unlit 2=BaseColor "
			u8"3=WorldNormal 4=Roughness 5=Metallic 6=Wireframe 7=Depth 8=SSAO "
			u8"9=SceneColorHDR 10=RTAlbedo 11=RTNormal 12=RTInstance 13=AmbientSH 14=Hi-Z "
			u8"15=Meshlet 16=PipelineAttribution "
			u8"17=TriangleDensity 18=ClusterLod 19=RasterClass 20=Overdraw(MPH) "
			u8"21=ShadingModel 22=WorldPosition 23=Velocity 24=LightComplexity "
			u8"25=Luminance(EV false color) 26=NumericCheck(NaN/Inf/負) 27=SSR "
			u8"28=VolumetricFog 29=SssDiffuse "
			u8"30=LightingOnly 31=DetailLighting 32=DirectOnly 33=IndirectOnly(ライティング内訳) "
			u8"34=MaterialID 35=ObjectID 36=TexelDensity 37=ShaderComplexity(要 r.VisBuffer 1))。"
			u8" preview.viewmode <mode> | preview.viewmode <sessionHex> <mode>(エディタ)",
			[](Span<const StringView> args)
			{
				// 1 引数=スタンドアロン(session 0)、2 引数=エディタ(先頭 = 窓 sessionId hex)。
				uint64_t sessionId{ 0 };
				int32_t mode{ 0 };
				const bool ok{ args.size() == 1 ? ParseI32(args[0], mode)
					: (args.size() >= 2 && ParseHexU64(args[0], sessionId) && ParseI32(args[1], mode)) };
				if (!ok || mode < 0 || mode >= static_cast<int32_t>(ViewMode::Count))
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.viewmode] 引数不正。 preview.viewmode [<sessionHex>] <0-37>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestViewMode(sessionId, mode);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEnvAsset{
			u8"preview.envasset",
			u8"cooked TextureCube アセットをプレビューの環境ソースにする(要パス登録)。"
			u8" preview.envasset <guidLow> <guidHigh> | preview.envasset <sessionHex> <guidLow> <guidHigh>",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				uint64_t low{ 0 };
				uint64_t high{ 0 };
				const bool ok{ args.size() == 2 ? (ParseHexU64(args[0], low) && ParseHexU64(args[1], high))
					: (args.size() >= 3 && ParseHexU64(args[0], sessionId)
						&& ParseHexU64(args[1], low) && ParseHexU64(args[2], high)) };
				if (!ok)
				{
					ZEN_LOG(LogPreviewSession, Warning,
						u8"[preview.envasset] 引数不足。 preview.envasset [<sessionHex>] <guidLow> <guidHigh>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEnvironmentAsset(sessionId, Guid{ low, high });
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewCollision{
			u8"preview.collision",
			u8"プレビュー中メッシュの内包コリジョン(凸包/トライメッシュ)をワイヤ表示: 0=Off 1=On。"
			u8" preview.collision <0|1> | preview.collision <sessionHex> <0|1>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				int32_t visible{ 1 };
				const bool ok{ args.size() == 1 ? ParseI32(args[0], visible)
					: (args.size() >= 2 && ParseHexU64(args[0], sessionId) && ParseI32(args[1], visible)) };
				if (!ok)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.collision] 引数不正。 preview.collision [<sessionHex>] <0|1>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestCollisionVisible(sessionId, visible != 0);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewLod{
			u8"preview.lod",
			u8"プレビュー中スキンメッシュの離散 LOD 強制: -1=自動(画面被覆率) 0..=固定。"
			u8" preview.lod <lod> | preview.lod <sessionHex> <lod>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				int32_t lod{ -1 };
				const bool ok{ args.size() == 1 ? ParseI32(args[0], lod)
					: (args.size() >= 2 && ParseHexU64(args[0], sessionId) && ParseI32(args[1], lod)) };
				if (!ok)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.lod] 引数不正。 preview.lod [<sessionHex>] <lod|-1>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestSkinnedLod(sessionId, lod);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEnvRot{
			u8"preview.envrot",
			u8"プレビュー HDR 環境の向き(Y 軸回転・度)。IBL と背景の両方に効く。"
			u8" preview.envrot <deg> | preview.envrot <sessionHex> <deg>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				float degrees{ 0.0f };
				if (!ParseSessionFloat(args, sessionId, degrees))
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.envrot] 引数不正。 preview.envrot [<sessionHex>] <deg>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEnvironmentRotation(sessionId, degrees);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEnvIntensity{
			u8"preview.envintensity",
			u8"プレビュー HDR 環境の強度(輝度スケール。1 = 等倍)。IBL と背景の両方に効く。"
			u8" preview.envintensity <scale> | preview.envintensity <sessionHex> <scale>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				float intensity{ 1.0f };
				if (!ParseSessionFloat(args, sessionId, intensity) || intensity < 0.0f)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.envintensity] 引数不正。 preview.envintensity [<sessionHex>] <scale>=0>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEnvironmentIntensity(sessionId, intensity);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEnvBackground{
			u8"preview.envbg",
			u8"プレビュー HDR 環境を背景に描くか: 0=Off(IBL のみ+チェッカー背景) 1=On。"
			u8" preview.envbg <0|1> | preview.envbg <sessionHex> <0|1>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				int32_t visible{ 1 };
				const bool ok{ args.size() == 1 ? ParseI32(args[0], visible)
					: (args.size() >= 2 && ParseHexU64(args[0], sessionId) && ParseI32(args[1], visible)) };
				if (!ok)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.envbg] 引数不正。 preview.envbg [<sessionHex>] <0|1>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEnvironmentBackground(sessionId, visible != 0);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEnvBlur{
			u8"preview.envblur",
			u8"プレビュー HDR 環境背景のぼかし(サンプル mip。0 = 鮮明)。IBL には影響しない。"
			u8" preview.envblur <mip> | preview.envblur <sessionHex> <mip>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				float mip{ 0.0f };
				if (!ParseSessionFloat(args, sessionId, mip) || mip < 0.0f)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.envblur] 引数不正。 preview.envblur [<sessionHex>] <mip>=0>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEnvironmentBackgroundBlur(sessionId, mip);
				}
			}
		};

		zen::ConsoleCommand g_cmdPreviewEnv{
			u8"preview.env",
			u8"プレビューの HDR 環境表示(既定 = 同梱 DefaultEnvironment.cooked.znasset): 0=Off(手続きスカイ) 1=On。"
			u8" preview.env <0|1> | preview.env <sessionHex> <0|1>(エディタ)",
			[](Span<const StringView> args)
			{
				uint64_t sessionId{ 0 };
				int32_t enabled{ 1 };
				const bool ok{ args.size() == 1 ? ParseI32(args[0], enabled)
					: (args.size() >= 2 && ParseHexU64(args[0], sessionId) && ParseI32(args[1], enabled)) };
				if (!ok)
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.env] 引数不正。 preview.env [<sessionHex>] <0|1>");
					return;
				}
				if (g_activePreviewSubsystem != nullptr)
				{
					g_activePreviewSubsystem->RequestEnvironmentEnabled(sessionId, enabled != 0);
				}
			}
		};
	}

	PreviewSessionSubsystem::PreviewSessionSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
		ResourceManager& resources, ViewportContextRegistry& viewports, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _renderSystem{ renderSystem }
		, _resources{ resources }
		, _viewports{ viewports }
		, _tickScheduler{ tickScheduler }
	{
	}

	PreviewSessionSubsystem::~PreviewSessionSubsystem() = default;

	void PreviewSessionSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // MeshPreviewReady の送信先
	}

	namespace
	{
		[[nodiscard]] StringView ToStringView(const std::u8string_view text) noexcept
		{
			return StringView{ text.data(), text.size() };
		}
	}

	void PreviewSessionSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		g_activePreviewSubsystem = this;

		// エディタ発のプレビュー要求は**自分で**受け取る(dispatcher へ登録。中央 switch や
		// 他サブシステムからの中継は無い = メッセージ追加はこのファイルだけで閉じる)。
		// 適用は既存の _ops キュー経由(受信はフレーム途中に来るため、実適用は FrameBegin)。
		EditorMessageDispatcher& messages{ _link->Messages() };
		messages.Register<OpenMeshPreviewMsg>([this](const OpenMeshPreviewMsg& msg, const ProductView<OpenMeshPreviewMsg>&)
			{
				(void)Open(PreviewRequest{ .assetGuid = msg.assetGuid, .requestId = msg.requestId,
					.sessionId = msg.sessionId, .assetType = msg.assetType });
			});
		messages.Register<CloseMeshPreviewMsg>([this](const CloseMeshPreviewMsg& msg, const ProductView<CloseMeshPreviewMsg>&)
			{
				Close(msg.sessionId);
			});
		messages.Register<SetAnimPreviewContextMsg>(
			[this](const SetAnimPreviewContextMsg& msg, const ProductView<SetAnimPreviewContextMsg>&)
			{
				_ops.push_back(PendingOp{ .kind = OpKind::AnimContext, .sessionId = msg.sessionId,
					.guid = msg.skeletonGuid, .requestId = msg.requestId, .guid2 = msg.clipGuid,
					.guid3 = msg.skinnedMeshGuid });
			});
		messages.Register<SetAnimPreviewStateMsg>(
			[this](const SetAnimPreviewStateMsg& msg, const ProductView<SetAnimPreviewStateMsg>&)
			{
				_ops.push_back(PendingOp{ .kind = OpKind::AnimState, .sessionId = msg.sessionId,
					.value = msg.playing != 0 ? 1 : 0, .value2 = msg.loop != 0 ? 1 : 0,
					.f0 = msg.rate, .f1 = msg.time, .seq = msg.seekSeq,
					.hash = msg.selectedJointPathHash });
			});
		messages.Register<SetEffectPreviewStateMsg>(
			[this](const SetEffectPreviewStateMsg& msg, const ProductView<SetEffectPreviewStateMsg>& view)
			{
				EffectPreviewState state{};
				state.restartSeq = msg.restartSeq;
				state.loop = msg.loop != 0;
				state.floor = msg.floor != 0;
				state.move = msg.move != 0;
				state.paused = msg.paused != 0;
				state.snapshotSeq = msg.snapshotSeq;
				const Span<const uint8_t> hidden{ view.ResolveOr(msg.hiddenParts) };
				state.hiddenParts.assign(hidden.begin(), hidden.end());
				RequestEffectState(msg.sessionId, state);
			});
		messages.Register<SetUiLayoutPreviewStateMsg>(
			[this](const SetUiLayoutPreviewStateMsg& msg, const ProductView<SetUiLayoutPreviewStateMsg>& view)
			{
				// view はこの呼び出しの間だけ有効 = 文字列は保留操作へコピーする。
				_ops.push_back(PendingOp{ .kind = OpKind::UiLayoutState, .sessionId = msg.sessionId,
					.value = static_cast<int32_t>(msg.designWidth),
					.path = String{ ToStringView(view.ResolveOr(msg.markup)) },
					.text = String{ ToStringView(view.ResolveOr(msg.selectedPath)) },
					.value2 = static_cast<int32_t>(msg.designHeight) });
			});
		messages.Register<MeshPreviewCollisionMsg>(
			[this](const MeshPreviewCollisionMsg& msg, const ProductView<MeshPreviewCollisionMsg>& view)
			{
				const Span<const float> points{ view.ResolveOr(msg.pointsXyz) };
				const Span<const uint32_t> hullPointCounts{ view.ResolveOr(msg.hullPointCounts) };
				const Span<const uint32_t> indices{ view.ResolveOr(msg.indices) };
				const Span<const uint32_t> hullIndexCounts{ view.ResolveOr(msg.hullIndexCounts) };
				RequestCollisionOverride(msg.sessionId,
					std::vector<float>{ points.begin(), points.end() },
					std::vector<uint32_t>{ hullPointCounts.begin(), hullPointCounts.end() },
					std::vector<uint32_t>{ indices.begin(), indices.end() },
					std::vector<uint32_t>{ hullIndexCounts.begin(), hullIndexCounts.end() });
			});

		// FrameBegin: 要求適用(コンソールは SceneSync ポンプ中や ImGui 構築中=描画中に実行されるため、
		// その場で窓の生成/破棄をしない — pending をフレーム冒頭で適用する)。
		_processTick.BindLambda([this](const TickInfo&) { ProcessRequests(); });
		_processTick.SetGroup(TickGroup::FrameBegin);
		_processTick.SetDebugName(u8"Preview.ProcessRequests");
		_tickScheduler.Register(_processTick);

		// PreRender: カメラ更新+ロード完了反映+全面 1 item の発行(描画=UiApplication::Tick より前)。
		_drawTick.BindLambda([this](const TickInfo& tick) { UpdateAndDraw(tick.deltaSeconds); });
		_drawTick.SetGroup(TickGroup::PreRender);
		_drawTick.SetDebugName(u8"Preview.UpdateAndDraw");
		_tickScheduler.Register(_drawTick);
		// フレーム末の retire 前進 / prevTransform 追従は描画側(RenderSystem::EndRenderFrame)が全シーン分を行う。
	}

	void PreviewSessionSubsystem::Deinitialize()
	{
		if (_link != nullptr)
		{
			// 自分の寿命が尽きたら配送表からも外す(dangling ハンドラを残さない)。
			_link->Messages().Unregister<OpenMeshPreviewMsg>();
			_link->Messages().Unregister<CloseMeshPreviewMsg>();
			_link->Messages().Unregister<MeshPreviewCollisionMsg>();
			_link->Messages().Unregister<SetAnimPreviewContextMsg>();
			_link->Messages().Unregister<SetAnimPreviewStateMsg>();
			_link->Messages().Unregister<SetEffectPreviewStateMsg>();
			_link->Messages().Unregister<SetUiLayoutPreviewStateMsg>();
		}
		_tickScheduler.Unregister(_drawTick);
		_tickScheduler.Unregister(_processTick);
		g_activePreviewSubsystem = nullptr;
		// UiApplication 破棄前に全窓の listener(生ポインタ)を外す。窓の実体は UiApplication::Shutdown が
		// 畳み、GPU 実体は rhi の遅延解放(フェンス完了待ち)に乗る。
		for (const std::unique_ptr<PreviewViewportSession>& session : _sessionPool)
		{
			session->DetachInput();
		}
		_active.clear();
		_free.clear();
		_sessionPool.clear();
		_link = nullptr;
	}

	PreviewSessionId PreviewSessionSubsystem::Open(const PreviewRequest& request)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::Open, .sessionId = request.sessionId,
			.guid = request.assetGuid, .requestId = request.requestId,
			.value = static_cast<int32_t>(request.assetType) });
		return request.sessionId;
	}

	void PreviewSessionSubsystem::Close(const PreviewSessionId sessionId)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::Close, .sessionId = sessionId });
	}

	PreviewViewportSession* PreviewSessionSubsystem::Find(const PreviewSessionId sessionId) noexcept
	{
		const auto it{ _active.find(sessionId) };
		return it != _active.end() ? it->second : nullptr;
	}

	void PreviewSessionSubsystem::RequestViewMode(const uint64_t sessionId, const int32_t viewMode)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::ViewMode, .sessionId = sessionId, .value = viewMode });
	}

	void PreviewSessionSubsystem::RequestEnvironmentEnabled(const uint64_t sessionId, const bool enabled)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EnvEnabled, .sessionId = sessionId, .value = enabled ? 1 : 0 });
	}

	void PreviewSessionSubsystem::RequestEnvironmentRotation(const uint64_t sessionId, const float degrees)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EnvRotation, .sessionId = sessionId, .f0 = degrees });
	}

	void PreviewSessionSubsystem::RequestEnvironmentIntensity(const uint64_t sessionId, const float intensity)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EnvIntensity, .sessionId = sessionId, .f0 = intensity });
	}

	void PreviewSessionSubsystem::RequestEnvironmentBackground(const uint64_t sessionId, const bool visible)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EnvBackground, .sessionId = sessionId, .value = visible ? 1 : 0 });
	}

	void PreviewSessionSubsystem::RequestEnvironmentBackgroundBlur(const uint64_t sessionId, const float mip)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EnvBlur, .sessionId = sessionId, .f0 = mip });
	}

	void PreviewSessionSubsystem::RequestCollisionVisible(const uint64_t sessionId, const bool visible)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::CollisionVisible, .sessionId = sessionId, .value = visible ? 1 : 0 });
	}

	void PreviewSessionSubsystem::RequestSkinnedLod(const uint64_t sessionId, const int32_t lod)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::SkinnedLod, .sessionId = sessionId, .value = lod });
	}

	void PreviewSessionSubsystem::RequestCollisionOverride(const uint64_t sessionId,
		std::vector<float> pointsXyz, std::vector<uint32_t> hullPointCounts,
		std::vector<uint32_t> indices, std::vector<uint32_t> hullIndexCounts)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::CollisionOverride, .sessionId = sessionId,
			.pointsXyz = std::move(pointsXyz), .hullPointCounts = std::move(hullPointCounts),
			.indices = std::move(indices), .hullIndexCounts = std::move(hullIndexCounts) });
	}

	ViewportId PreviewSessionSubsystem::FindViewport(const uint64_t sessionId) noexcept
	{
		PreviewViewportSession* session{ Find(sessionId) };
		return session != nullptr ? session->Viewport() : ViewportId::invalid();
	}

	PreviewSessionSubsystem* PreviewSessionSubsystem::GetActive() noexcept
	{
		return g_activePreviewSubsystem;
	}

	void PreviewSessionSubsystem::NotifyAssetReloaded(const Guid& guid)
	{
		for (const auto& [sessionId, session] : _active)
		{
			if (session->IsShowingMesh(guid))
			{
				session->RefreshMesh();
			}
		}
	}

	void PreviewSessionSubsystem::RequestEnvironmentAsset(const uint64_t sessionId, const Guid& cubeGuid)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EnvAsset, .sessionId = sessionId, .guid = cubeGuid });
	}

	void PreviewSessionSubsystem::RequestOpenMeshFile(const StringView absolutePath)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::MeshFile, .path = String{ absolutePath } });
	}

	void PreviewSessionSubsystem::RequestOpenPrefabFile(const StringView absolutePath)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::PrefabFile, .path = String{ absolutePath } });
	}

	void PreviewSessionSubsystem::RequestOpenUiLayoutFile(const StringView absolutePath)
	{
		String markup{};
		{
			std::ifstream file{ std::filesystem::path{ std::u8string{ absolutePath.data(), absolutePath.size() } }, std::ios::binary };
			const std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
			markup = StringView{ reinterpret_cast<const char8_t*>(text.data()), text.size() };
		}
		if (markup.IsEmpty())
		{
			ZEN_LOG(LogPreviewSession, Warning, u8"[preview.uilayoutfile] 読めない: {Path}", String{ absolutePath }.c_str());
			return;
		}
		// エディタと同じ順序: Open(UI レイアウト)→ 状態(マークアップ + 選択)。guid は表示に使われない。
		_ops.push_back(PendingOp{ .kind = OpKind::Open, .sessionId = 0, .guid = Guid::Generate(),
			.value = static_cast<int32_t>(ResUiLayout::kTypeId.value) });
		_ops.push_back(PendingOp{ .kind = OpKind::UiLayoutState, .sessionId = 0, .path = std::move(markup),
			.text = g_uiLayoutFileSelection });
	}

	void PreviewSessionSubsystem::RequestOpenEffectFile(const StringView absolutePath)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EffectFile, .path = String{ absolutePath } });
	}

	void PreviewSessionSubsystem::RequestEffectState(const uint64_t sessionId, const EffectPreviewState& state)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EffectState, .sessionId = sessionId, .requestId = state.snapshotSeq,
			.value = state.loop ? 1 : 0, .value2 = state.floor ? 1 : 0, .seq = state.restartSeq,
			.hash = (state.move ? 1u : 0u) | (state.paused ? 2u : 0u), .flags = state.hiddenParts });
	}

	void PreviewSessionSubsystem::RequestEffectSnapshot(const uint64_t sessionId)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::EffectSnapshot, .sessionId = sessionId });
	}

	EffectPreviewState PreviewSessionSubsystem::ToEffectState(const PendingOp& op)
	{
		EffectPreviewState state{};
		state.restartSeq = op.seq;
		state.loop = op.value != 0;
		state.floor = op.value2 != 0;
		state.move = (op.hash & 1u) != 0;
		state.paused = (op.hash & 2u) != 0;
		state.snapshotSeq = static_cast<uint32_t>(op.requestId);
		state.hiddenParts = op.flags;
		return state;
	}

	void PreviewSessionSubsystem::RequestScreenshot(const uint64_t sessionId, const StringView fileName)
	{
		_ops.push_back(PendingOp{ .kind = OpKind::Screenshot, .sessionId = sessionId, .path = String{ fileName } });
	}

	void PreviewSessionSubsystem::RequestRegisterAssetFile(const StringView absolutePath)
	{
		_pendingRegisterFiles.emplace_back(absolutePath);
	}

	void PreviewSessionSubsystem::RequestRegisterAssetDirectory(const StringView absoluteDir)
	{
		// スタンドアロンデバッグ専用の一括登録(cooked ディレクトリ全体を実験台に載せる入口)。
		// 列挙は std::filesystem(エディタランタイム=開発環境限定。製品ランタイムはこの経路を持たない)。
		std::error_code listError{};
		const std::filesystem::path directory{
			std::u8string_view{ absoluteDir.data(), absoluteDir.size() } };
		size_t count{ 0 };
		for (std::filesystem::directory_iterator it{ directory, listError };
			!listError && it != std::filesystem::directory_iterator{}; it.increment(listError))
		{
			if (!it->is_regular_file() || it->path().extension() != ".znasset")
			{
				continue;
			}
			const std::u8string filePath{ it->path().u8string() };
			_pendingRegisterFiles.emplace_back(StringView{ filePath.c_str(), filePath.size() });
			++count;
		}
		if (listError)
		{
			ZEN_LOG(LogPreviewSession, Warning, u8"[asset.registerdir] ディレクトリを列挙できません: {Path}",
				absoluteDir);
			return;
		}
		ZEN_LOG(LogPreviewSession, Info, u8"[asset.registerdir] {Count} 件の .znasset を登録キューに積みました", count);
	}

	ResourceId PreviewSessionSubsystem::EnsureDefaultEnvironment()
	{
		if (!_defaultEnvironmentResolved)
		{
			_defaultEnvironmentResolved = true;
			// 既定環境 = エンジン同梱の cooked TextureCube .znasset(GUID 固定)。無ければ手続きスカイ。
			const Path cookedPath{ PathOps::Combine(Paths::EngineDirectory(),
				u8"Content/Preview/DefaultEnvironment.cooked.znasset") };
			_defaultEnvironmentCube = _resources.RegisterAssetFile(cookedPath.c_str());
			if (!_defaultEnvironmentCube.IsValid())
			{
				ZEN_LOG(LogPreviewSession, Info,
					u8"既定環境アセットなし({Path})— 手続きスカイを使用します", cookedPath.GetData());
			}
		}
		return _defaultEnvironmentCube;
	}

	PreviewViewportSession& PreviewSessionSubsystem::AcquireSession(const uint64_t sessionId)
	{
		if (const auto it{ _active.find(sessionId) }; it != _active.end())
		{
			return *it->second; // 同一 sessionId は既存窓を再利用
		}
		PreviewViewportSession* session{ nullptr };
		if (!_free.empty())
		{
			session = _free.back(); // 閉じた窓(hidden)を再利用=窓数を同時最大で頭打ちに
			_free.pop_back();
		}
		else
		{
			_sessionPool.push_back(
				std::make_unique<PreviewViewportSession>(_renderSystem, _resources, _viewports));
			session = _sessionPool.back().get();
		}
		_active.emplace(sessionId, session);
		return *session;
	}

	void PreviewSessionSubsystem::ReleaseSession(const uint64_t sessionId)
	{
		_deferredEffectState.erase(sessionId);
		_lastEffectState.erase(sessionId);
		_deferredUiLayoutState.erase(sessionId);
		const auto it{ _active.find(sessionId) };
		if (it == _active.end())
		{
			return;
		}
		it->second->Hide();       // 非表示=描画/Present から外れる(窓/swapchain はプールで生存)
		_free.push_back(it->second);
		_active.erase(it);
	}

	void PreviewSessionSubsystem::ProcessRequests()
	{
		// asset.registerfile の保留分(スタンドアロンデバッグ: 依存アセットの事前登録)。
		if (!_pendingRegisterFiles.empty())
		{
			for (const String& path : _pendingRegisterFiles)
			{
				const ResourceId registered{ _resources.RegisterAssetFile(path.c_str()) };
				if (!registered.IsValid())
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[asset.registerfile] 登録に失敗しました(非 ZNAS/読めない): {Path}",
						path.GetData());
				}
			}
			_pendingRegisterFiles.clear();
		}

		// ×ボタン(WM_CLOSE)= スタンドアロン窓のクローズ。埋め込み窓はエディタ側が閉じる(× は無い)。
		for (const auto& [sessionId, session] : _active)
		{
			if (session->ConsumeWindowCloseRequest())
			{
				_ops.push_back(PendingOp{ .kind = OpKind::Close, .sessionId = sessionId });
			}
		}

		// 保留操作を順に適用する(到着順=エディタの Open→envasset 等の依存順を保つ)。
		// ここで _ops へ追加されうる(× クローズ)ので index 走査。
		for (size_t i{ 0 }; i < _ops.size(); ++i)
		{
			PendingOp op{ std::move(_ops[i]) };
			switch (op.kind)
			{
			case OpKind::Close:
			{
				ReleaseSession(op.sessionId);
				break;
			}
			case OpKind::MeshFile:
			{
				// パス直指定(スタンドアロンデバッグ): 登録の裏口で Guid 化して session 0 の Open へ。
				const ResourceId registered{ _resources.RegisterAssetFile(op.path.c_str()) };
				if (!registered.IsValid())
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.meshfile] 登録に失敗しました(非 ZNAS/読めない)");
					break;
				}
				_ops.push_back(PendingOp{ .kind = OpKind::Open, .sessionId = 0, .guid = registered.value });
				break;
			}
			case OpKind::EffectFile:
			{
				// パス直指定(スタンドアロンデバッグ): Effect として Open へ = Effect コントローラへ振り分ける。
				const ResourceId registered{ _resources.RegisterAssetFile(op.path.c_str()) };
				if (!registered.IsValid())
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.effectfile] 登録に失敗しました(非 ZNAS/読めない)");
					break;
				}
				_ops.push_back(PendingOp{ .kind = OpKind::Open, .sessionId = 0, .guid = registered.value,
					.value = static_cast<int32_t>(ResEffect::kTypeId.value) });
				break;
			}
			case OpKind::Screenshot:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->RequestScreenshot(op.path);
				}
				break;
			}
			case OpKind::PrefabFile:
			{
				// パス直指定(スタンドアロンデバッグ): 'PRFB' として Open へ = Prefab コントローラへ振り分ける。
				const ResourceId registered{ _resources.RegisterAssetFile(op.path.c_str()) };
				if (!registered.IsValid())
				{
					ZEN_LOG(LogPreviewSession, Warning, u8"[preview.prefabfile] 登録に失敗しました(非 ZNAS/読めない)");
					break;
				}
				_ops.push_back(PendingOp{ .kind = OpKind::Open, .sessionId = 0, .guid = registered.value,
					.value = static_cast<int32_t>(ResPrefab::kTypeId.value) });
				break;
			}
			case OpKind::Open:
			{
				PreviewViewportSession& session{ AcquireSession(op.sessionId) };
				session.EnsureWindowOpen();
				// 再利用窓は前回の表示状態を持つので既定へ戻す(エディタの新規窓の初期 UI と一致させる)。
				session.SetViewMode(ViewMode::Lit);
				session.SetEnvironmentEnabled(true);
				// 環境表示設定も既定へ(エディタは Open 後にユーザー設定を送り直す)。
				session.SetEnvironmentRotation(0.0f);
				session.SetEnvironmentIntensity(1.0f);
				session.SetEnvironmentBackgroundVisible(true);
				session.SetEnvironmentBackgroundBlur(0.0f);
				// 新規/再利用の窓に既定環境を適用(project の envasset op が後続なら上書きされる)。
				if (const ResourceId defaultEnv{ EnsureDefaultEnvironment() }; defaultEnv.IsValid())
				{
					session.ShowEnvironmentCube(defaultEnv.value);
				}
				if (op.guid.IsValid())
				{
					const uint64_t requestId{ op.requestId != 0 ? op.requestId : ++_requestCounter };
					// アセット型で表示コントローラを振り分ける(0 = StaticMesh 既定・'PRFB' = Prefab・
					// 'MATL' = Material(プレビュー球))。
					if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResPrefab::kTypeId)
					{
						session.ShowPrefab(op.guid, requestId);
					}
					else if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResMaterial::kTypeId
						|| AssetTypeId{ static_cast<uint32_t>(op.value) } == AssetTypeIds::kMaterialInstance)
					{
						// 'MATI' の cook 産物は 'MATL'(自己完結)なので表示経路は Material と共通。
						session.ShowMaterial(op.guid, requestId);
					}
					else if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResEffect::kTypeId)
					{
						session.ShowEffect(op.guid, requestId);
						if (const auto deferred{ _deferredEffectState.find(op.sessionId) }; deferred != _deferredEffectState.end())
						{
							const PendingOp& state{ deferred->second };
							session.SetEffectPreviewState(ToEffectState(state));
							_lastEffectState[op.sessionId] = state;
							_deferredEffectState.erase(deferred);
						}
					}
					else if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResUiLayout::kTypeId)
					{
						// 表示の中身は SetUiLayoutPreviewStateMsg(エディタの未保存マークアップ)で届く。
						session.ShowUiLayout();
						if (const auto deferred{ _deferredUiLayoutState.find(op.sessionId) }; deferred != _deferredUiLayoutState.end())
						{
							session.SetUiLayoutPreviewState(deferred->second.path.ToView(), deferred->second.text.ToView(),
								deferred->second.value, deferred->second.value2);
							_deferredUiLayoutState.erase(deferred);
						}
					}
					else if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResSkinnedMesh::kTypeId)
					{
						session.ShowSkinnedMesh(op.guid, requestId);
					}
					else if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResSkeleton::kTypeId)
					{
						session.ShowSkeleton(op.guid, requestId);
					}
					else if (AssetTypeId{ static_cast<uint32_t>(op.value) } == ResAnimClip::kTypeId)
					{
						// 表示は後続の SetAnimPreviewContextMsg(エディタが skeleton を解決した組)が担う。
						// ここでは窓の確保と Ready 返信だけ行う(guid 単体では skeleton が分からない)。
					}
					else
					{
						session.ShowStaticMesh(op.guid, requestId);
					}
				}
				// エディタへの準備完了通知(窓の割当/再表示のたび=エディタが再埋め込みできる)。
				if (_link != nullptr)
				{
					MeshPreviewReadyMsg ready{};
					ready.sessionId = op.sessionId;
					ready.hwnd = session.WindowHandle();
					_link->Send(ready);
				}
				break;
			}
			case OpKind::ViewMode:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetViewMode(static_cast<ViewMode>(op.value));
				}
				break;
			}
			case OpKind::EnvEnabled:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetEnvironmentEnabled(op.value != 0);
				}
				break;
			}
			case OpKind::EnvAsset:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->ShowEnvironmentCube(op.guid);
				}
				break;
			}
			case OpKind::EnvRotation:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) }) { session->SetEnvironmentRotation(op.f0); }
				break;
			}
			case OpKind::EnvIntensity:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) }) { session->SetEnvironmentIntensity(op.f0); }
				break;
			}
			case OpKind::EnvBackground:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) }) { session->SetEnvironmentBackgroundVisible(op.value != 0); }
				break;
			}
			case OpKind::EnvBlur:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) }) { session->SetEnvironmentBackgroundBlur(op.f0); }
				break;
			}
			case OpKind::CollisionVisible:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetCollisionVisible(op.value != 0);
				}
				break;
			}
			case OpKind::SkinnedLod:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetSkinnedLod(op.value);
				}
				break;
			}
			case OpKind::CollisionOverride:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetCollisionOverride(std::move(op.pointsXyz), std::move(op.hullPointCounts),
						std::move(op.indices), std::move(op.hullIndexCounts));
				}
				break;
			}
			case OpKind::AnimContext:
			{
				// Open(窓確保)が先行して届いている前提(TCP+_ops の順序保証)。
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					const uint64_t requestId{ op.requestId != 0 ? op.requestId : ++_requestCounter };
					if (op.guid2.IsValid())
					{
						session->ShowAnimClip(op.guid, op.guid2, op.guid3, requestId);
					}
					else
					{
						session->ShowSkeleton(op.guid, requestId);
					}
				}
				break;
			}
			case OpKind::AnimState:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetAnimPlaybackState(op.value != 0, op.value2 != 0, op.f0, op.f1, op.seq, op.hash);
				}
				break;
			}
			case OpKind::EffectState:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetEffectPreviewState(ToEffectState(op));
					_lastEffectState[op.sessionId] = op;
				}
				else
				{
					_deferredEffectState[op.sessionId] = op; // セッションができたら適用(Open の case)
				}
				break;
			}
			case OpKind::EffectSnapshot:
			{
				PreviewViewportSession* session{ Find(op.sessionId) };
				if (session == nullptr)
				{
					break;
				}
				PendingOp& last{ _lastEffectState[op.sessionId] }; // 未送信なら既定の状態(kind 以外は既定値 = loop/floor は下で立てる)
				if (last.kind != OpKind::EffectState)
				{
					last = PendingOp{ .kind = OpKind::EffectState, .sessionId = op.sessionId, .value = 1, .value2 = 1 };
				}
				++last.requestId;
				session->SetEffectPreviewState(ToEffectState(last));
				break;
			}
			case OpKind::UiLayoutState:
			{
				if (PreviewViewportSession* session{ Find(op.sessionId) })
				{
					session->SetUiLayoutPreviewState(op.path.ToView(), op.text.ToView(), op.value, op.value2);
				}
				else
				{
					_deferredUiLayoutState[op.sessionId] = op; // セッションができたら適用(Open の case)
				}
				break;
			}
			}
		}
		_ops.clear();
	}

	void PreviewSessionSubsystem::UpdateAndDraw(const float deltaSeconds)
	{
		// 全窓(可視のみ内部で描画。hidden はプールで待機)。
		for (const std::unique_ptr<PreviewViewportSession>& session : _sessionPool)
		{
			session->UpdateAndDraw(deltaSeconds);
		}

		// Effect プレビューの粒のスナップショット(要求に応えて 1 回)。要約は常にログへ(スタンドアロン検証の手がかり)。
		for (const auto& [sessionId, session] : _active)
		{
			EffectPreviewSnapshotInfo snapshot{};
			if (!session->ConsumeEffectSnapshot(snapshot))
			{
				continue;
			}
			for (size_t i = 0; i < snapshot.snapshot.parts.size(); ++i)
			{
				const EffectPartSnapshot& p{ snapshot.snapshot.parts[i] };
				uint32_t firstSlot{ p.slots.empty() ? 0xFFFFFFFFu : p.slots[0] };
				// 奥行きソートの検査(並べている Part だけ): 鍵(= ~奥行き)が非減少 = 遠い順、表示番号が 0..alive-1 の置換。
				if (!p.sortedKeys.empty())
				{
					uint32_t inversions{ 0 };
					for (size_t k = 1; k < p.sortedKeys.size(); ++k)
					{
						inversions += p.sortedKeys[k - 1] > p.sortedKeys[k] ? 1u : 0u;
					}
					std::vector<uint8_t> seen(p.alive, 0);
					uint32_t badIndices{ 0 };
					for (const uint32_t index : p.sortedIndices)
					{
						if (index >= p.alive || seen[index] != 0)
						{
							++badIndices;
							continue;
						}
						seen[index] = 1;
					}
					ZEN_LOG(LogPreviewSession, Info, u8"[preview.effectsnapshot] part={Part} sorted={Count} inversions={Inv} badIndices={Bad}",
						static_cast<uint32_t>(i), static_cast<uint32_t>(p.sortedKeys.size()), inversions, badIndices);
				}
				ZEN_LOG(LogPreviewSession, Info,
					u8"[preview.effectsnapshot] seq={Seq} step={Step} t={Time} part={Part} alive={Alive}/{Capacity} particleBytes={PB} displayBytes={DB} firstSlot={Slot}",
					snapshot.snapshotSeq, snapshot.snapshot.step, snapshot.snapshot.time, static_cast<uint32_t>(i), p.alive, p.capacity,
					static_cast<uint32_t>(p.particles.size()), static_cast<uint32_t>(p.display.size()), firstSlot);
			}
			if (_link != nullptr)
			{
				SendEffectSnapshot(sessionId, snapshot);
			}
		}

		// Effect プレビューの指標(約 4 回 / 秒)。スタンドアロン(送り先なし)でも preview.effectstats でログへ出せる。
		for (const auto& [sessionId, session] : _active)
		{
			EffectPreviewStatsInfo effectStats{};
			if (!session->ConsumeEffectStats(effectStats))
			{
				continue;
			}
			if (_logEffectStats)
			{
				for (size_t i = 0; i < effectStats.parts.size(); ++i)
				{
					const EffectPreviewStatsInfo::Part& p{ effectStats.parts[i] };
					ZEN_LOG(LogPreviewSession, Info,
						u8"[preview.effectstats] t={Time} part={Part} alive={Alive}/{Capacity} born/s={Born} peak={Peak} nan={Nan} outOfBounds={Out} restarts={Restarts}",
						effectStats.time, static_cast<uint32_t>(i), p.alive, p.capacity, p.spawnedPerSecond, p.maxAlive, p.nanCount,
						p.outOfBounds ? 1 : 0, effectStats.restarts);
				}
				for (size_t i = 0; i < effectStats.channels.size(); ++i)
				{
					const EffectPreviewStatsInfo::Channel& c{ effectStats.channels[i] };
					ZEN_LOG(LogPreviewSession, Info, u8"[preview.effectstats] channel={Channel} written={Written} overflow={Overflow}",
						static_cast<uint32_t>(i), c.written, c.overflow);
				}
			}
			if (_link != nullptr)
			{
				SendEffectStats(sessionId, effectStats);
			}
		}

		// アニメプレビューの返送(document = ロード完了時 1 回 / time = 権威時刻の変化時)。
		// sessionId が要るので active(sessionId→窓)側を回す。
		if (_link == nullptr)
		{
			return;
		}
		for (const auto& [sessionId, session] : _active)
		{
			AnimPreviewDocumentInfo info{};
			if (session->ConsumeAnimDocument(info) && info.skeleton != nullptr)
			{
				SendAnimDocument(sessionId, info);
			}
			AnimPreviewTimeInfo timeInfo{};
			if (session->ConsumeAnimTimeChanged(timeInfo))
			{
				AnimPreviewTimeMsg timeMsg{};
				timeMsg.sessionId = sessionId;
				timeMsg.time = timeInfo.time;
				timeMsg.playing = timeInfo.playing ? 1 : 0;
				timeMsg.selectedJointPathHash = timeInfo.selectedJointPathHash;
				timeMsg.localTranslationX = timeInfo.local.translation.GetX();
				timeMsg.localTranslationY = timeInfo.local.translation.GetY();
				timeMsg.localTranslationZ = timeInfo.local.translation.GetZ();
				timeMsg.localRotationX = timeInfo.local.rotation.GetX();
				timeMsg.localRotationY = timeInfo.local.rotation.GetY();
				timeMsg.localRotationZ = timeInfo.local.rotation.GetZ();
				timeMsg.localRotationW = timeInfo.local.rotation.GetW();
				timeMsg.localScale = timeInfo.local.scale;
				timeMsg.modelTranslationX = timeInfo.model.translation.GetX();
				timeMsg.modelTranslationY = timeInfo.model.translation.GetY();
				timeMsg.modelTranslationZ = timeInfo.model.translation.GetZ();
				timeMsg.modelRotationX = timeInfo.model.rotation.GetX();
				timeMsg.modelRotationY = timeInfo.model.rotation.GetY();
				timeMsg.modelRotationZ = timeInfo.model.rotation.GetZ();
				timeMsg.modelRotationW = timeInfo.model.rotation.GetW();
				timeMsg.modelScale = timeInfo.model.scale;
				_link->Send(timeMsg);
			}
			uint64_t pickedJoint{ 0 };
			if (session->ConsumeAnimJointPicked(pickedJoint))
			{
				AnimPreviewJointPickedMsg pickedMsg{};
				pickedMsg.sessionId = sessionId;
				pickedMsg.jointPathHash = pickedJoint;
				_link->Send(pickedMsg);
			}
		}

		// UI レイアウトプレビューの出来事(クリックのノード選択・表示結果)。
		for (const auto& [sessionId, session] : _active)
		{
			UiLayoutPreviewEvent event{};
			while (session->ConsumeUiLayoutEvent(event))
			{
				_link->Send<UiLayoutPreviewEventMsg>([&](ProductBlobBuilder<UiLayoutPreviewEventMsg>& builder)
					{
						UiLayoutPreviewEventMsg& root{ builder.Root() };
						root.sessionId = sessionId;
						root.kind = static_cast<uint32_t>(event.kind);
						const StringView text{ event.text.ToView() };
						root.text = builder.AppendString(std::u8string_view{ text.GetData(), text.Len() });
					});
			}
		}
	}

	void PreviewSessionSubsystem::SendAnimDocument(const uint64_t sessionId,
		const AnimPreviewDocumentInfo& info)
	{
		_link->Send<AnimPreviewDocumentMsg>([&](ProductBlobBuilder<AnimPreviewDocumentMsg>& builder)
			{
				AnimPreviewDocumentMsg& root{ builder.Root() };
				root.sessionId = sessionId;
				root.requestId = info.requestId;
				root.skeletonGuid = info.skeletonGuid;
				root.clipGuid = info.clipGuid;

				// joint 木+bind local TRS(joints と同順の '\n' 連結名)。
				const SkeletonData& skeleton{ *info.skeleton };
				std::vector<AnimPreviewJoint> joints{};
				joints.reserve(skeleton.joints.size());
				std::u8string names{};
				for (const SkeletonJointData& joint : skeleton.joints)
				{
					AnimPreviewJoint out{};
					out.pathHash = joint.pathHash;
					out.parentIndex = joint.parentIndex;
					out.translationX = joint.bindTranslation.GetX();
					out.translationY = joint.bindTranslation.GetY();
					out.translationZ = joint.bindTranslation.GetZ();
					out.rotationX = joint.bindRotation.GetX();
					out.rotationY = joint.bindRotation.GetY();
					out.rotationZ = joint.bindRotation.GetZ();
					out.rotationW = joint.bindRotation.GetW();
					out.scaleX = joint.bindScale.GetX();
					out.scaleY = joint.bindScale.GetY();
					out.scaleZ = joint.bindScale.GetZ();
					joints.push_back(out);
					if (!names.empty())
					{
						names.push_back(u8'\n');
					}
					names.append(joint.name.GetData(), joint.name.ToView().Len());
				}
				// 文字列は span より先に tail へ積む(ConsoleCatalog と同じ順序規約)。
				root.jointNames = builder.AppendString(std::u8string_view{ names });
				root.joints = builder.Append(Span<const AnimPreviewJoint>{ joints.data(), joints.size() });

				// クリップ情報+結合診断(Skeleton ビューアは全て 0/空)。
				if (info.clip != nullptr)
				{
					const AnimClipData& clip{ *info.clip };
					root.duration = clip.duration;
					root.frameRate = clip.frameRate;
					root.frameCount = clip.frameCount;
					root.trackCount = static_cast<uint32_t>(clip.jointPathHashes.size());
					root.matchedTrackCount = static_cast<uint32_t>(
						clip.jointPathHashes.size() - info.missingTrackHashes.size());
					root.hasClip = 1;
					root.hasRootMotion = clip.rootMotion.empty() ? 0 : 1;
					root.missingTrackHashes = builder.Append(info.missingTrackHashes);
					std::vector<AnimPreviewMarker> markers{};
					markers.reserve(clip.markers.size());
					for (const AnimClipMarker& marker : clip.markers)
					{
						markers.push_back(AnimPreviewMarker{ .markerHash = marker.markerHash,
							.time = marker.time });
					}
					root.markers = builder.Append(Span<const AnimPreviewMarker>{ markers.data(), markers.size() });
				}
			});
	}

	void PreviewSessionSubsystem::SendEffectSnapshot(const uint64_t sessionId, const EffectPreviewSnapshotInfo& info)
	{
		// 1 フレームの上限(EditorLink の MaxFrameBytes = 16MB)に収める: 入らない Part は寸法と alive だけ(omitted)。
		constexpr uint64_t kBudgetBytes{ 12ull * 1024ull * 1024ull };
		std::vector<EffectPreviewSnapshotPart> parts{};
		std::vector<uint32_t> slots{};
		std::vector<uint8_t> bytes{};
		for (const EffectPartSnapshot& p : info.snapshot.parts)
		{
			EffectPreviewSnapshotPart out{};
			out.capacity = p.capacity;
			out.alive = p.alive;
			out.particleBytes = static_cast<uint32_t>(p.particles.size());
			out.displayBytes = static_cast<uint32_t>(p.display.size());
			const uint64_t need{ p.particles.size() + p.display.size() + p.slots.size() * 4ull };
			if (bytes.size() + slots.size() * 4ull + need > kBudgetBytes)
			{
				out.omitted = 1;
				parts.push_back(out);
				continue;
			}
			out.slotOffset = static_cast<uint32_t>(slots.size());
			slots.insert(slots.end(), p.slots.begin(), p.slots.end());
			out.particleOffset = static_cast<uint32_t>(bytes.size());
			const auto* particles{ reinterpret_cast<const uint8_t*>(p.particles.data()) };
			bytes.insert(bytes.end(), particles, particles + p.particles.size());
			out.displayOffset = static_cast<uint32_t>(bytes.size());
			const auto* display{ reinterpret_cast<const uint8_t*>(p.display.data()) };
			bytes.insert(bytes.end(), display, display + p.display.size());
			parts.push_back(out);
		}
		_link->Send<EffectPreviewSnapshotMsg>([&](ProductBlobBuilder<EffectPreviewSnapshotMsg>& builder)
			{
				EffectPreviewSnapshotMsg& root{ builder.Root() };
				root.sessionId = sessionId;
				root.snapshotSeq = info.snapshotSeq;
				root.step = info.snapshot.step;
				root.time = info.snapshot.time;
				root.parts = builder.Append(Span<const EffectPreviewSnapshotPart>{ parts.data(), parts.size() });
				root.slots = builder.Append(Span<const uint32_t>{ slots.data(), slots.size() });
				root.bytes = builder.Append(Span<const uint8_t>{ bytes.data(), bytes.size() });
			});
	}

	void PreviewSessionSubsystem::SendEffectStats(const uint64_t sessionId, const EffectPreviewStatsInfo& info)
	{
		_link->Send<EffectPreviewStatsMsg>([&](ProductBlobBuilder<EffectPreviewStatsMsg>& builder)
			{
				EffectPreviewStatsMsg& root{ builder.Root() };
				root.sessionId = sessionId;
				root.time = info.time;
				root.restarts = info.restarts;
				std::vector<EffectPreviewPartStats> parts{};
				parts.reserve(info.parts.size());
				for (const EffectPreviewStatsInfo::Part& p : info.parts)
				{
					EffectPreviewPartStats out{};
					out.capacity = p.capacity;
					out.alive = p.alive;
					out.spawnedPerSecond = p.spawnedPerSecond;
					out.nanCount = p.nanCount;
					out.maxAlive = p.maxAlive;
					out.hasBounds = p.hasBounds ? 1 : 0;
					out.outOfBounds = p.outOfBounds ? 1 : 0;
					out.boundsMinX = p.boundsMin.GetX();
					out.boundsMinY = p.boundsMin.GetY();
					out.boundsMinZ = p.boundsMin.GetZ();
					out.boundsMaxX = p.boundsMax.GetX();
					out.boundsMaxY = p.boundsMax.GetY();
					out.boundsMaxZ = p.boundsMax.GetZ();
					parts.push_back(out);
				}
				std::vector<EffectPreviewChannelStats> channels{};
				channels.reserve(info.channels.size());
				for (const EffectPreviewStatsInfo::Channel& c : info.channels)
				{
					channels.push_back(EffectPreviewChannelStats{ .written = c.written, .overflow = c.overflow,
						.droppedByGeneration = c.droppedByGeneration });
				}
				root.parts = builder.Append(Span<const EffectPreviewPartStats>{ parts.data(), parts.size() });
				root.channels = builder.Append(Span<const EffectPreviewChannelStats>{ channels.data(), channels.size() });
			});
	}
}
