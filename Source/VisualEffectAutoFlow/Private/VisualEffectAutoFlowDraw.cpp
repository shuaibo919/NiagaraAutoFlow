#include "VisualEffectAutoFlowDraw.h"

#include "Components/SceneCaptureComponent2D.h"
#include "Dom/JsonObject.h"

#if __has_include("MeshDrawGpuProbe.h")
#include "DynamicRHI.h"
#include "MeshDrawGpuProbe.h"
#include "NiagaraComponent.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include <atomic>
#endif

namespace VisualEffectAutoFlowDraw
{
#if __has_include("MeshDrawGpuProbe.h")
	struct FRecord
	{
		FRenderQueryRHIRef Start, End;
		FString Material;
		int32 Instance = INDEX_NONE;
		bool bIndirect = false;
	};

	struct FProbe final : IMeshDrawGpuProbe
	{
		TMap<const FPrimitiveSceneProxy*, int32> Proxies;
		TArray<FRecord> Pool;
		std::atomic<int32> Next{0};

		bool Initialize(const TArray<UNiagaraComponent*>& Instances, FString& Error)
		{
			for (int32 I = 0; I < Instances.Num(); ++I)
			{
				const auto* Proxy = Instances[I] ? Instances[I]->GetSceneProxy() : nullptr;
				if (!Proxy || Proxies.Contains(Proxy))
				{
					Error = TEXT("No unique scene proxy for every active instance.");
					return false;
				}
				Proxies.Add(Proxy, I);
			}
			// Allocate on the game thread. Worker tasks can claim distinct records concurrently.
			Pool.SetNum(FMath::Clamp(Instances.Num() * 8, 128, 1024));
			for (FRecord& Entry : Pool)
			{
				Entry.Start = RHICreateRenderQuery(RQT_AbsoluteTime);
				Entry.End = RHICreateRenderQuery(RQT_AbsoluteTime);
				if (!Entry.Start || !Entry.End)
				{
					Error = TEXT("Could not allocate GPU timestamp queries for draw sampling.");
					return false;
				}
			}
			return true;
		}

		virtual FRHIRenderQuery* Begin(FRHICommandList& Cmd, const FPrimitiveSceneProxy* Proxy,
			const FString& Material, bool bIndirect) override
		{
			const int32* Instance = Proxies.Find(Proxy);
			if (!Instance) { return nullptr; }
			const int32 Slot = Next.fetch_add(1, std::memory_order_relaxed);
			if (!Pool.IsValidIndex(Slot)) { return nullptr; }
			FRecord& Entry = Pool[Slot];
			Entry.Instance = *Instance;
			Entry.Material = Material;
			Entry.bIndirect = bIndirect;
			Cmd.EndRenderQuery(Entry.Start);
			// The matching mesh draw hook submits End on the same command list.
			return Entry.End.GetReference();
		}

		void Resolve_RenderThread(FJsonObject& Data, FString& Error) const
		{
			const int32 Count = Next.load(std::memory_order_relaxed);
			if (Count == 0)
			{
				Error = TEXT("No mesh draw command matched a replay instance proxy in this view.");
				return;
			}
			if (Count > Pool.Num())
			{
				Error = TEXT("Draw timestamp capacity exceeded. Partial results discarded.");
				return;
			}
			uint64 TotalUs = 0;
			int32 ZeroCount = 0;
			TArray<TSharedPtr<FJsonValue>> Draws;
			Draws.Reserve(Count);
			// Only Begin() reservations have issued queries. Never read the rest of the pool.
			for (int32 I = 0; I < Count; ++I)
			{
				const FRecord& Entry = Pool[I];
				uint64 Start = 0, End = 0;
				if (Entry.Instance == INDEX_NONE || !RHIGetRenderQueryResult(Entry.Start, Start, true)
					|| !RHIGetRenderQueryResult(Entry.End, End, true) || End < Start || End - Start > MAX_uint32)
				{
					Error = TEXT("Incomplete GPU timestamps for matching mesh draws.");
					return;
				}
				auto Row = MakeShared<FJsonObject>();
				Row->SetNumberField(TEXT("instance"), Entry.Instance);
				Row->SetStringField(TEXT("material"), Entry.Material);
				Row->SetBoolField(TEXT("indirect"), Entry.bIndirect);
				Row->SetNumberField(TEXT("ms"), double(End - Start) / 1000.0);
				Draws.Add(MakeShared<FJsonValueObject>(Row));
				TotalUs += End - Start;
				ZeroCount += End == Start ? 1 : 0;
			}
			Data.SetArrayField(TEXT("draws"), MoveTemp(Draws));
			Data.SetNumberField(TEXT("drawCount"), Count);
			Data.SetNumberField(TEXT("totalMs"), double(TotalUs) / 1000.0);
			Data.SetNumberField(TEXT("zeroDurationDraws"), ZeroCount);
		}
	};

	static void DrainDrawCommands()
	{
		ENQUEUE_RENDER_COMMAND(AutoFlowDrainDraws)([](FRHICommandListImmediate& Cmd)
		{
			FRDGBuilder::WaitForAsyncExecuteTask();
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		});
		FlushRenderingCommands();
	}

	static void Sample(USceneCaptureComponent2D& View, const TArray<UNiagaraComponent*>& Instances,
		FJsonObject& Data, FString& Error)
	{
		if (!GDynamicRHI || GDynamicRHI->GetInterfaceType() != ERHIInterfaceType::D3D12)
		{
			Error = TEXT("Per-draw timestamps require D3D12 in this build.");
			return;
		}
		DrainDrawCommands();
		FProbe Probe;
		if (!Probe.Initialize(Instances, Error)) { return; }
		if (!IMeshDrawGpuProbe::Set(nullptr, &Probe))
		{
			Error = TEXT("Another draw probe is already active.");
			return;
		}
		View.CaptureScene();
		// Keep the probe and query pool alive until all parallel draw commands have finished.
		DrainDrawCommands();
		if (!IMeshDrawGpuProbe::Set(&Probe, nullptr))
		{
			Error = TEXT("Draw probe ownership changed mid-capture.");
			return;
		}
		ENQUEUE_RENDER_COMMAND(AutoFlowResolveDraws)([&Probe, &Data, &Error](FRHICommandListImmediate&)
		{
			Probe.Resolve_RenderThread(Data, Error);
		});
		FlushRenderingCommands();
	}
#endif

	TSharedRef<FJsonObject> Measure(USceneCaptureComponent2D& View,
		const TArray<UNiagaraComponent*>& Instances, int32 Tick)
	{
		auto Data = MakeShared<FJsonObject>();
		Data->SetNumberField(TEXT("tick"), Tick);
		Data->SetStringField(TEXT("scope"), TEXT("Separate frozen replay capture. Matching mesh draw commands only, grouped by replay proxy. Timestamp instrumentation affects overlap. Zero spans can reflect microsecond quantization. Diagnostic only, not additive to scene time."));
		FString Error;
#if __has_include("MeshDrawGpuProbe.h")
		Sample(View, Instances, *Data, Error);
#else
		Error = TEXT("MeshDrawGpuProbe engine hook unavailable.");
#endif
		Data->SetBoolField(TEXT("available"), Error.IsEmpty());
		Data->SetStringField(TEXT("reason"), Error);
		return Data;
	}
}
