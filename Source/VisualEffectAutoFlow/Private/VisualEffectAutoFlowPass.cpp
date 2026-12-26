#include "VisualEffectAutoFlowPass.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "EngineModule.h"
#include "RenderGraphBuilder.h"
#include "RendererInterface.h"
#include "RHICommandList.h"
#include "SceneViewExtension.h"

namespace VisualEffectAutoFlowPass
{
	// The capture's outer timestamps already exist. Four internal markers partition that
	// interval, using exactly the same graphics queue and absolute timestamp clock.
	enum EBoundary : int32 { BeforeBase, AfterBase, AfterOpaque, Overlay, BoundaryCount };

	struct FSample final : ISceneViewExtension, TSharedFromThis<FSample>
	{
		FRenderQueryRHIRef Markers[BoundaryCount];
		bool bAmbiguous = false;

		void Mark(FRDGBuilder& Graph, EBoundary Boundary)
		{
			auto& Query = Markers[Boundary];
			if (Query)
			{
				// Multiple views or repeated hooks cannot be mapped to a single camera interval.
				bAmbiguous = true;
				return;
			}
			Query = RHICreateRenderQuery(RQT_AbsoluteTime);
			if (Query)
			{
				// Parameterless passes are never culled. Do not introduce a GPU wait here.
				Graph.AddPass(RDG_EVENT_NAME("VisualEffectAutoFlow.GpuBoundary"), ERDGPassFlags::None,
					[Ref = Query](FRHICommandList& Cmd) { Cmd.EndRenderQuery(Ref); });
			}
		}

		virtual void PreRenderBasePass_RenderThread(FRDGBuilder& Graph, bool) override
		{
			Mark(Graph, BeforeBase);
		}

		virtual void PostRenderBasePassDeferred_RenderThread(FRDGBuilder& Graph, FSceneView& View,
			const FRenderTargetBindingSlots&, TRDGUniformBufferRef<FSceneTextureUniformParameters>) override
		{
			Mark(Graph, AfterBase);
			// These two renderer delegates are global. Register only on the render thread for
			// this graph, match the exact view and remove even if a callback never fires.
			auto Bind = [&](EBoundary Boundary)
			{
				return FPostOpaqueRenderDelegate::CreateLambda(
					[Self = AsShared(), GraphId = &Graph, ViewId = &View, Boundary](FPostOpaqueRenderParameters& Params)
					{
						if (Params.GraphBuilder == GraphId && Params.Uid == ViewId)
						{
							Self->Mark(*Params.GraphBuilder, Boundary);
						}
					});
			};
			IRendererModule& Renderer = GetRendererModule();
			const FDelegateHandle OpaqueHandle = Renderer.RegisterPostOpaqueRenderDelegate(Bind(AfterOpaque));
			const FDelegateHandle OverlayHandle = Renderer.RegisterOverlayRenderDelegate(Bind(Overlay));
			Graph.AddPostExecuteCallback([OpaqueHandle, OverlayHandle]()
			{
				GetRendererModule().RemovePostOpaqueRenderDelegate(OpaqueHandle);
				GetRendererModule().RemoveOverlayRenderDelegate(OverlayHandle);
			});
		}
	};

	TSharedRef<FSample> Capture(USceneCaptureComponent2D& Camera)
	{
		auto Sample = MakeShared<FSample>();
		TSharedPtr<ISceneViewExtension, ESPMode::ThreadSafe> Extension = Sample;
		Camera.SceneViewExtensions.Add(Extension);
		Camera.CaptureScene();
		// CaptureScene has copied its extensions to its own view family on the game thread.
		Camera.SceneViewExtensions.RemoveAll([&](const auto& Item) { return Item.Pin() == Extension; });
		return Sample;
	}

	TSharedRef<FJsonObject> Statistics(TArray<double>& Times)
	{
		TArray<TSharedPtr<FJsonValue>> Samples;
		const int32 N = Times.Num();
		Samples.Reserve(N);
		for (double Ms : Times) { Samples.Add(MakeShared<FJsonValueNumber>(Ms)); }
		Times.Sort();
		auto Stats = MakeShared<FJsonObject>();
		Stats->SetNumberField(TEXT("n"), N);
		Stats->SetNumberField(TEXT("p50"), Times[(N - 1) / 2]);
		Stats->SetNumberField(TEXT("p95"), Times[FMath::CeilToInt(N * 0.95) - 1]);
		Stats->SetArrayField(TEXT("samples"), MoveTemp(Samples));
		return Stats;
	}

	void FSeries::Resolve_RenderThread(const FSample& Sample, uint64 Start, uint64 End)
	{
		if (!Error.IsEmpty()) { return; }
		if (Sample.bAmbiguous)
		{
			Error = TEXT("Repeated scene capture render hooks. Pass attribution requires one deferred view.");
			return;
		}
		uint64 Previous = Start;
		for (int32 I = 0; I < BoundaryCount; ++I)
		{
			uint64 Stamp = 0;
			if (!Sample.Markers[I] || !RHIGetRenderQueryResult(Sample.Markers[I], Stamp, true)
				|| Stamp < Previous || Stamp > End)
			{
				Error = FString::Printf(TEXT("Missing or out-of-range GPU boundary %d at tick %d. Check deferred capture support."),
					I, Windows[BoundaryCount].Num() + 1);
				return;
			}
			// Adjacent queries can quantize to the same microsecond. Keep the pair aligned.
			Windows[I].Add(double(Stamp - Previous) / 1000.0);
			Previous = Stamp;
		}
		Windows[BoundaryCount].Add(double(End - Previous) / 1000.0);
	}

	void FSeries::Publish(FJsonObject& Data, int32 Expected)
	{
		static constexpr struct { const TCHAR* Name; const TCHAR* Scope; } Labels[] = {
			{ TEXT("preBase"), TEXT("Capture start to PreRenderBasePass. Includes setup, depth and early occlusion.") },
			{ TEXT("basePass"), TEXT("PreRenderBasePass to PostRenderBasePassDeferred. Includes forward light preparation and base draws.") },
			{ TEXT("opaqueToFX"), TEXT("After base to PostOpaque. Includes lighting, fog and opaque FX work.") },
			{ TEXT("translucencyWindow"), TEXT("PostOpaque to Overlay. Includes translucency, distortion, velocities, composition and other late draws.") },
			{ TEXT("captureTail"), TEXT("Overlay to capture end. Includes remaining scene work and capture output.") }
		};
		static_assert(UE_ARRAY_COUNT(Labels) == UE_ARRAY_COUNT(Windows) && UE_ARRAY_COUNT(Windows) == BoundaryCount + 1);
		if (!Error.IsEmpty() || Windows[BoundaryCount].Num() != Expected)
		{
			Data.SetStringField(TEXT("passGpuError"), Error.IsEmpty() ? TEXT("Incomplete GPU pass windows.") : Error);
			return;
		}
		auto Result = MakeShared<FJsonObject>();
		for (int32 I = 0; I <= BoundaryCount; ++I)
		{
			auto Stats = Statistics(Windows[I]);
			Stats->SetStringField(TEXT("scope"), Labels[I].Scope);
			Result->SetObjectField(Labels[I].Name, Stats);
		}
		Data.SetObjectField(TEXT("passGpuMs"), Result);
	}
}
