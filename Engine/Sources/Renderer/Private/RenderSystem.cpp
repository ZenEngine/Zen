#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <utility>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderSystem, Info, All);

	RenderSystem::RenderSystem(std::unique_ptr<rhi::Device> device)
		: _device{ std::move(device) }
		, _uploads{ *_device }
		, _samplers{ *_device }
		, _renderTextures{ *_device, _uploads }
		, _renderMeshes{ *_device, _uploads }
		, _shaders{}
		, _materials{ *_device }
		, _renderTerrains{ *_device, _uploads, _materials }
		, _materialShaders{ *_device, _shaders }
		, _psoCache{ *_device }
	{
		RegisterDefaultRenderPipelineNodes(); // 語彙(未登録の id だけ。プラグインの差し替えは上書きしない)
	}

	RenderSystem::~RenderSystem() = default; // メンバ逆順: pipeline 群 → サービス群 → device の順で破棄される

	void RenderSystem::RegisterScene(RenderScene& scene)
	{
		_scenes.push_back(&scene);
	}

	void RenderSystem::UnregisterScene(RenderScene& scene)
	{
		const auto it{ std::find(_scenes.begin(), _scenes.end(), &scene) };
		ZEN_ASSERT_MSG(it != _scenes.end(), u8"未登録の RenderScene を UnregisterScene した");
		if (it != _scenes.end())
		{
			_scenes.erase(it);
		}
	}

	void RenderSystem::EndRenderFrame()
	{
		ZEN_ASSERT_MSG(!RenderSceneWriteGate::IsFrozen(),
			u8"EndRenderFrame は全窓の Execute 後(freeze 解除後)に呼ぶこと");
		// 描いた状態が次フレームの prev になる。描かれなかったシーン(非表示のプレビュー等)も進める =
		// 再表示の初回に古い prev との差分が velocity に出ない。
		for (RenderScene* scene : _scenes)
		{
			scene->EndRenderFrame();
		}
		// retire 済み旧世代の実破棄(所有はここ = 全シーン共有。in-flight の GPU 参照は RHI の遅延破棄が守る)。
		// 保持者の付け替えは retire と同じ同期点(結線層の flush)で行う契約 = 以後の描画は旧世代を読まない。
		_renderTerrains.DrainRetired();
		_renderMeshes.DrainRetired();
		_renderTextures.DrainRetired();
	}

	RenderPipeline& RenderSystem::GetOrCreateViewportPipeline(
		const uint64_t viewportId, const RenderPipelineDesc& desc)
	{
		const auto it{ _viewportPipelines.find(viewportId) };
		if (it != _viewportPipelines.end())
		{
			RenderPipeline& pipeline{ *it->second };
			if (pipeline.RegistryGeneration() != RenderPipelineNodeRegistry::Get().Generation())
			{
				// 登録簿/カスタマイザの世代が進んだ(プラグインの load/unload・r.XeSS 等の切替)。ノードは永続リソース
				// (履歴以外の GPU 実体・SDK コンテキスト)を所有するので、破棄前に GPU を待つ(切替は稀な操作)。
				_device->WaitIdle();
				RebuildReport report{};
				RebuildPipeline(viewportId, pipeline, report);
			}
			return pipeline;
		}
		return *_viewportPipelines.emplace(viewportId,
			std::make_unique<RenderPipeline>(*_device, _shaders, _psoCache, desc)).first->second;
	}

	RenderPipeline* RenderSystem::FindViewportPipeline(const uint64_t viewportId) noexcept
	{
		const auto it{ _viewportPipelines.find(viewportId) };
		return it != _viewportPipelines.end() ? it->second.get() : nullptr;
	}

	RenderSystem::RebuildReport RenderSystem::RebuildStalePipelines()
	{
		const uint64_t generation{ RenderPipelineNodeRegistry::Get().Generation() };
		RebuildReport report{};
		for (auto& [id, pipeline] : _viewportPipelines)
		{
			if (pipeline->RegistryGeneration() == generation)
			{
				continue;
			}
			RebuildPipeline(id, *pipeline, report);
		}
		return report;
	}

	void RenderSystem::RebuildPipeline(const uint64_t viewportId, RenderPipeline& pipeline, RebuildReport& report)
	{
		if (pipeline.Rebuild())
		{
			++report.rebuilt;
			return;
		}
		// Recipe が通らない(プラグインのノードが消えた/能力が欠けた)。標準 Recipe へ戻して古いコードへの参照を断つ。
		ZEN_LOG(LogRenderSystem, Warning,
			u8"[RenderSystem] viewport {Id} のパイプラインは現在の登録簿では Recipe を再構成できません。標準 Recipe へフォールバックします",
			viewportId);
		if (pipeline.RebuildWithRecipe(DefaultRenderPipelineRecipe(pipeline.Settings())))
		{
			++report.fellBack;
		}
		else
		{
			ZEN_LOG(LogRenderSystem, Error,
				u8"[RenderSystem] viewport {Id} のパイプラインは標準 Recipe でも再構成できません(古い実体のまま。プラグインを unload してはいけない)",
				viewportId);
			++report.failed;
		}
	}

	void RenderSystem::DestroyViewportPipeline(const uint64_t viewportId)
	{
		_viewportPipelines.erase(viewportId);
	}

	RenderViewState& RenderSystem::GetOrCreateViewState(const uint64_t viewportId)
	{
		const auto it{ _viewStates.find(viewportId) };
		if (it != _viewStates.end())
		{
			return *it->second;
		}
		return *_viewStates.emplace(viewportId, std::make_unique<RenderViewState>(*_device)).first->second;
	}

	RenderViewState* RenderSystem::FindViewState(const uint64_t viewportId) noexcept
	{
		const auto it{ _viewStates.find(viewportId) };
		return it != _viewStates.end() ? it->second.get() : nullptr;
	}

	void RenderSystem::DestroyViewState(const uint64_t viewportId)
	{
		_viewStates.erase(viewportId);
	}

	GpuMaterial RenderSystem::RegisterDevFallbackMaterial(uint32_t albedoSrvIndex)
	{
		// 中立グレー(GpuMaterial 既定の baseColor=0.8)。彩度のある既定色は白ライトでも色被りして見えるため
		// 使わない(以前パレット先頭の赤が「既定で赤い」の原因になっていた)。
		GpuMaterial record{};
		record.albedoTextureIndex = albedoSrvIndex;
		const uint32_t paramOffset{ _materials.Register(record) };
		// 既定(fallback)マテリアルとして宣言する。上書きマテリアルを持たない slot は結線層
		// (RenderSceneBinder)がこれで描く(使用時に MaterialSystem から読む)。
		// GPU 反映は RenderPipeline がフレーム先頭で積む MaterialSystem::Flush が行う。
		_materials.SetFallbackParamOffset(paramOffset);
		return record;
	}
}
