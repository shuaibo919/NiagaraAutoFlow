#include "VisualEffectAutoFlowToolset_Performance.h"

#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowReports.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGPUProfilerInterface.h"
#include "NiagaraPlatformSet.h"
#include "NiagaraScript.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "Particles/ParticlePerfStatsManager.h"
#include "RHIGlobals.h"
#include "RenderCommandFence.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowToolset_Performance)

#if WITH_PER_SYSTEM_PARTICLE_PERF_STATS
namespace VisualEffectAutoFlowPerformance
{
	struct FSeries
	{
		TArray<double> Values;

		void WriteTiming(FJsonObject& Parent, const FString& Key) const
		{
			const auto Stats = Summarize();
			if (Values.IsEmpty() || Stats->GetNumberField(TEXT("peak")) == 0)
			{
				Parent.SetField(Key, MakeShared<FJsonValueNull>());
			}
			else { Parent.SetObjectField(Key, Stats); }
		}

		TSharedRef<FJsonObject> Summarize() const
		{
			const auto Json = MakeShared<FJsonObject>();
			Json->SetNumberField(TEXT("n"), Values.Num());
			if (Values.IsEmpty()) { return Json; }
			TArray<double> Sorted(Values);
			Sorted.Sort();
			Json->SetNumberField(TEXT("p50"), Sorted[(Sorted.Num() - 1) / 2]);
			Json->SetNumberField(TEXT("p95"), Sorted[FMath::DivideAndRoundUp(Sorted.Num() * 95, 100) - 1]);
			Json->SetNumberField(TEXT("peak"), Sorted.Last());
			double Sum = 0;
			for (double Value : Sorted) { Sum += Value; }
			Json->SetNumberField(TEXT("sum"), Sum);
			return Json;
		}
	};

	// GT and RT write disjoint series. Consume them only after deregistration and the RT fence.
	class FListener final : public FParticlePerfStatsListener
	{
	public:
		FListener(UNiagaraSystem* System, int32 Count, int32 Skip)
			: Key(System), FrameLimit(Count), SkipGT(Skip), SkipRT(Skip) {}
		const TWeakObjectPtr<const UFXSystemAsset> Key;
		const int32 FrameLimit;
		int32 SkipGT;
		int32 SkipRT;
		TFunction<void()> StartReader;
		FSeries GTOnly, Total, Activation, Waits, Instances;
		FSeries Render, GPU;
		int32 ActiveFrames = 0;
		bool bEnded = false;

		virtual bool NeedsWorldStats() const override { return false; }
		virtual bool NeedsSystemStats() const override { return true; }
		virtual bool NeedsComponentStats() const override { return false; }
		virtual void End() override { bEnded = true; }

		virtual bool Tick() override
		{
			// The first BeginFrame consumes counters from before the listener was attached.
			if (SkipGT > 0)
			{
				if (--SkipGT == 0 && StartReader) { StartReader(); }
				return true;
			}
			FScopeLock Lock(&FParticlePerfStatsManager::SystemToPerfStatsGuard);
			const auto* Entry = FParticlePerfStatsManager::SystemToPerfStats.Find(Key);
			const FParticlePerfStats_GT* Data = Entry ? &(*Entry)->GetGameThreadStats() : nullptr;
			ActiveFrames += Data && Data->NumInstances > 0 ? 1 : 0;
			Instances.Values.Add(Data ? Data->NumInstances : 0);
			GTOnly.Values.Add(Data ? FPlatformTime::ToMilliseconds64(Data->GetTotalCycles_GTOnly()) : 0);
			Total.Values.Add(Data ? FPlatformTime::ToMilliseconds64(Data->GetTotalCycles()) : 0);
			Activation.Values.Add(Data ? FPlatformTime::ToMilliseconds64(Data->ActivationCycles.Load()) : 0);
			Waits.Values.Add(Data ? FPlatformTime::ToMilliseconds64(Data->WaitCycles) : 0);
			// The manager still enqueues this frame's TickRT before unregistering us.
			return GTOnly.Values.Num() < FrameLimit;
		}

		virtual void TickRT() override
		{
			if (SkipRT > 0) { --SkipRT; return; }
			FScopeLock Lock(&FParticlePerfStatsManager::SystemToPerfStatsGuard);
			const auto* Entry = FParticlePerfStatsManager::SystemToPerfStats.Find(Key);
			Render.Values.Add(Entry ? FPlatformTime::ToMilliseconds64((*Entry)->GetRenderThreadStats().GetTotalCycles()) : 0);
			if (Entry)
			{
				const auto& Data = (*Entry)->GetGPUStats();
				if (Data.NumInstances > 0) { GPU.Values.Add(Data.GetTotalMicroseconds() / 1000.0); }
			}
		}
	};

#if WITH_NIAGARA_GPU_PROFILER
	// UE 5.8 has five query slots per dispatch interface. The public callback contains
	// neither a source frame number nor a discriminator between a stage and a custom event.
	static constexpr int32 QuerySlots = 5;
	static constexpr int32 DrainLimit = QuerySlots + 2;

	struct FStageLabel
	{
		int32 Compiled = 0;
		int32 Enabled = 0;
		int32 StageIndex = INDEX_NONE;
		FGuid UsageId;
		bool bDataInterface = false;

		const TCHAR* Kind(FName Name) const
		{
			const bool bBuiltIn = Name == UNiagaraSimulationStageBase::ParticleSpawnUpdateName;
			if (Name.IsNone()) { return TEXT("UnknownOrCustom"); }
			if (Compiled > 1 || Enabled > 1 || (bBuiltIn && Enabled) || (bDataInterface && (Compiled || Enabled)))
			{
				return TEXT("Ambiguous");
			}
			if (Compiled == 1)
			{
				if (bBuiltIn) { return TEXT("ParticleSpawnUpdate"); }
				return Enabled == 1 && UsageId.IsValid() ? TEXT("SimulationStage") : TEXT("CompiledStageUnmatched");
			}
			return bDataInterface ? TEXT("DataInterfaceCandidate") : TEXT("UnknownOrCustom");
		}
	};

	struct FEmitterLabels
	{
		FString Id;
		FString Name;
		TMap<FName, FStageLabel> Labels;

		void Init(const FNiagaraEmitterHandle& Handle, const FVersionedNiagaraEmitterData& Data)
		{
			Id = Handle.GetId().ToString(EGuidFormats::DigitsWithHyphens);
			Name = Handle.GetName().ToString();
			const auto& Stages = Data.GetSimulationStages();
			for (int32 Index = 0; Index < Stages.Num(); ++Index)
			{
				const auto* Stage = Stages[Index];
				if (!Stage || !Stage->bEnabled) { continue; }
				auto& Label = Labels.FindOrAdd(Stage->SimulationStageName);
				++Label.Enabled;
				Label.StageIndex = Index;
				if (Stage->Script) { Label.UsageId = Stage->Script->GetUsageId(); }
			}
			if (const UNiagaraScript* Script = Data.GetGPUComputeScript())
			{
				const auto& Executable = Script->GetVMExecutableData();
				for (const auto& DI : Executable.DataInterfaceInfo) { Labels.FindOrAdd(DI.Name).bDataInterface = true; }
				for (const auto& Meta : Executable.SimulationStageMetaData)
				{
					++Labels.FindOrAdd(Meta.SimulationStageName).Compiled;
					if (!Meta.IterationDataInterface.IsNone()) { Labels.FindOrAdd(Meta.IterationDataInterface).bDataInterface = true; }
					for (FName DI : Meta.InputDataInterfaces) { Labels.FindOrAdd(DI).bDataInterface = true; }
					for (FName DI : Meta.OutputDestinations) { Labels.FindOrAdd(DI).bDataInterface = true; }
				}
			}
		}
	};

	struct FDispatchGroup
	{
		FString EmitterId;
		FString EmitterName;
		FName StageName;
		FStageLabel Label;
		FSeries Dispatches;
		FSeries PerFrame;

		TSharedRef<FJsonObject> Describe(const FString& Key, FJsonObject& Legacy) const
		{
			const auto Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("key"), Key);
			Entry->SetStringField(TEXT("emitterHandleId"), EmitterId);
			Entry->SetStringField(TEXT("emitterName"), EmitterName);
			Entry->SetStringField(TEXT("stageName"), StageName.ToString());
			const FString Kind = Label.Kind(StageName);
			Entry->SetStringField(TEXT("kind"), Kind);
			if (Kind == TEXT("SimulationStage"))
			{
				Entry->SetStringField(TEXT("usageId"), Label.UsageId.ToString(EGuidFormats::DigitsWithHyphens));
				Entry->SetNumberField(TEXT("stageIndex"), Label.StageIndex);
			}
			Entry->SetNumberField(TEXT("compiledMatches"), Label.Compiled);
			Entry->SetNumberField(TEXT("enabledMatches"), Label.Enabled);
			Entry->SetBoolField(TEXT("dataInterfaceNameMatch"), Label.bDataInterface);
			const auto Samples = Dispatches.Summarize();
			Legacy.SetObjectField(Key, Samples);
			Entry->SetObjectField(TEXT("dispatchMs"), Samples);
			PerFrame.WriteTiming(*Entry, TEXT("gpuFrameMs"));
			return Entry;
		}
	};
#endif

	struct FCapture
	{
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncPerformance> Result;
		TStrongObjectPtr<UNiagaraSystem> Source;
		TSharedPtr<FListener, ESPMode::ThreadSafe> Listener;
		FString Revision;
		FString SystemPath;
		FString PairId;
		FString PairRole;
		FString Output;
		int32 Frames = 0;
		int32 QualityLevel = 0;
		bool bRequestedDispatches = false;
		FString GPUUnavailable;
		int32 SkipFrames = 1;
		int32 DrainFrames = 0;
		int32 Callbacks = 0;
		int32 LateFrames = 0;
		int32 OverLimitFrames = 0;
		int32 MissingEmitter = 0;
		int32 OwnerMismatch = 0;
		int32 EmitterOnly = 0;
		int32 InvalidTimings = 0;
		TMap<uintptr_t, int32> ContextFrames;
		FSeries GPUFrames;
#if WITH_NIAGARA_GPU_PROFILER
		FNiagaraGpuProfilerListener DispatchListener;
		TMap<FVersionedNiagaraEmitterWeakPtr, FEmitterLabels> Emitters;
		TMap<FString, FDispatchGroup> Groups;
		TOptional<uint64> DrainStart;

		void AddDispatches(const FNiagaraGpuFrameResultsPtr& Frame)
		{
			check(IsInGameThread());
			if (!Frame) { return; }
			++Callbacks;
			// One result is one completed GPU profiler frame for one dispatch interface.
			// Parallel worlds and multiple results arriving in a GT tick stay separate.
			const bool bFull = ContextFrames.FindRef(Frame->OwnerContext) >= Frames;
			TMap<FString, double> Totals;
			double FrameMs = 0.0;
			for (const auto& Dispatch : Frame->DispatchResults)
			{
				const auto* Component = Cast<UNiagaraComponent>(Dispatch.OwnerComponent.Get());
				const auto* Emitter = Emitters.Find(Dispatch.OwnerEmitter);
				if (!Emitter || Emitter->Id.IsEmpty() || !Dispatch.OwnerEmitter.Emitter.IsValid())
				{
					if (Component && Component->GetAsset() == Source.Get()) { ++MissingEmitter; }
					continue;
				}
				if (Component && Component->GetAsset() != Source.Get()) { ++OwnerMismatch; continue; }
				if (bFull) { ++OverLimitFrames; return; }
				if (!Component) { ++EmitterOnly; }
				// A failed or reversed timestamp pair can wrap the unsigned subtraction.
				if (Dispatch.DurationMicroseconds > MAX_uint32) { ++InvalidTimings; continue; }
				const FString Key = Emitter->Id + TEXT("/") + Dispatch.StageName.ToString();
				FDispatchGroup& Group = Groups.FindOrAdd(Key);
				if (Group.EmitterId.IsEmpty())
				{
					Group.EmitterId = Emitter->Id;
					Group.EmitterName = Emitter->Name;
					Group.StageName = Dispatch.StageName;
					Group.Label = Emitter->Labels.FindRef(Dispatch.StageName);
				}
				const double Ms = Dispatch.DurationMicroseconds / 1000.0;
				Group.Dispatches.Values.Add(Ms);
				Totals.FindOrAdd(Key) += Ms;
				FrameMs += Ms;
			}
			if (!Totals.IsEmpty())
			{
				++ContextFrames.FindOrAdd(Frame->OwnerContext);
				if (DrainStart.IsSet()) { ++LateFrames; }
				GPUFrames.Values.Add(FrameMs);
				for (const auto& Pair : Totals) { Groups.FindChecked(Pair.Key).PerFrame.Values.Add(Pair.Value); }
			}
		}
#endif

		void Prepare()
		{
#if WITH_NIAGARA_GPU_PROFILER
			// The paired asset may have no active GPU emitters. Its GT/RT samples must
			// still begin on precisely the same OnBeginFrame as its partner's.
			if (!PairId.IsEmpty()) { SkipFrames = QuerySlots; }
			const IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.Niagara.GpuProfiling.Enabled"));
			if (!FApp::CanEverRender() || GUsingNullRHI) { GPUUnavailable = TEXT("NoRenderingRHI"); }
			else if (!GSupportsTimestampRenderQueries) { GPUUnavailable = TEXT("TimestampQueriesUnsupported"); }
			else if (!Enabled || !Enabled->GetBool()) { GPUUnavailable = TEXT("GpuProfilingDisabled"); }
			else
			{
				for (const FNiagaraEmitterHandle& Handle : Source->GetEmitterHandles())
				{
					const auto* Data = Handle.GetEmitterData();
					if (!Data || Data->SimTarget != ENiagaraSimTarget::GPUComputeSim
						|| !Handle.GetIsEnabled() || !Handle.IsAllowedByScalability()) { continue; }
					const auto Key = Handle.GetInstance().ToWeakPtr();
					if (FEmitterLabels* Existing = Emitters.Find(Key)) { Existing->Id.Reset(); }
					else { Emitters.Add(Key).Init(Handle, *Data); }
				}
				if (Emitters.IsEmpty()) { GPUUnavailable = TEXT("NoEnabledGPUEmitterOnPlatform"); }
				else if (bRequestedDispatches) { SkipFrames = QuerySlots; }
			}
#else
			GPUUnavailable = TEXT("GPUProfilerNotCompiled");
#endif
			Listener = MakeShared<FListener, ESPMode::ThreadSafe>(Source.Get(), Frames, SkipFrames);
#if WITH_NIAGARA_GPU_PROFILER
			if (GPUUnavailable.IsEmpty())
			{
				// This callback only runs on GT while the job owns the registered listener.
				Listener->StartReader = [this]()
				{
					if (bRequestedDispatches)
					{
						DispatchListener.SetHandler([this](const FNiagaraGpuFrameResultsPtr& Frame) { AddDispatches(Frame); });
					}
					DispatchListener.SetEnabled(true);
				};
			}
#endif
			FParticlePerfStatsManager::AddListener(Listener, false);
		}

		bool AwaitReadback()
		{
#if WITH_NIAGARA_GPU_PROFILER
			if (bRequestedDispatches && GPUUnavailable.IsEmpty())
			{
				if (!DrainStart.IsSet())
				{
					// Stop requesting queries. Keep the handler alive for already submitted
					// timestamps. A render-command fence alone does not drain GPU queries.
					DispatchListener.SetEnabled(false);
					DrainStart = GFrameCounter;
				}
				DrainFrames = int32(GFrameCounter - DrainStart.GetValue());
				return DrainFrames < DrainLimit;
			}
#endif
			return false;
		}

		void Detach()
		{
#if WITH_NIAGARA_GPU_PROFILER
			DispatchListener.SetEnabled(false);
			DispatchListener.SetHandler(nullptr);
#endif
			if (!Listener->bEnded) { FParticlePerfStatsManager::RemoveListener(Listener.Get()); }
			Listener->StartReader = nullptr;
		}

		void WriteDispatches(FJsonObject& Json) const
		{
			FString Status = TEXT("Sampled");
			if (!bRequestedDispatches) { Status = TEXT("NotRequested"); }
			else if (!GPUUnavailable.IsEmpty()) { Status = GPUUnavailable; }
			else if (!Callbacks) { Status = TEXT("NoGpuFrameReadback"); }
			else if (GPUFrames.Values.IsEmpty())
			{
				if (InvalidTimings) { Status = TEXT("InvalidGpuTimestamps"); }
				else if (OwnerMismatch) { Status = TEXT("ComponentSystemMismatch"); }
				else if (MissingEmitter) { Status = TEXT("EmitterNotIdentified"); }
				else { Status = TEXT("NoMatchingDispatches"); }
			}
			else if (!GPUFrames.Values.ContainsByPredicate([](double Ms) { return Ms > 0; }))
			{
				Status = TEXT("NoNonzeroGpuTiming");
			}
			Json.SetBoolField(TEXT("requestedDispatches"), bRequestedDispatches);
			Json.SetStringField(TEXT("dispatchStatus"), Status);
			Json.SetStringField(TEXT("dispatchScope"), TEXT("dispatchMs measures individual dispatches. gpuFrameMs sums only matching dispatches within one profiler result per context, omitting absent groups. Labels use exact emitter/version and compiled names. The event does not encode an authored stage ID or a DI flag. No draw timings."));
			const auto Window = MakeShared<FJsonObject>();
			Window->SetStringField(TEXT("scope"), TEXT("Bounded readback, not source frame IDs. Other GPU readers may be active. At most the first requested number of matching frames per context. No GT/RT join or guarantee of a complete drain."));
			Window->SetNumberField(TEXT("skippedBeginFrames"), SkipFrames);
			Window->SetNumberField(TEXT("drainFrames"), DrainFrames);
			Window->SetNumberField(TEXT("callbacksAllContexts"), Callbacks);
			Window->SetNumberField(TEXT("matchedContexts"), ContextFrames.Num());
			Window->SetNumberField(TEXT("matchedGpuFrames"), GPUFrames.Values.Num());
			Window->SetNumberField(TEXT("matchedDuringDrain"), LateFrames);
			Window->SetNumberField(TEXT("excludedOverLimitFrames"), OverLimitFrames);
			Window->SetNumberField(TEXT("unidentifiedEmitterDispatches"), MissingEmitter);
			Window->SetNumberField(TEXT("componentMismatchDispatches"), OwnerMismatch);
			Window->SetNumberField(TEXT("emitterOnlyDispatches"), EmitterOnly);
			Window->SetNumberField(TEXT("invalidTimestampDispatches"), InvalidTimings);
			GPUFrames.WriteTiming(*Window, TEXT("gpuFrameMs"));
			Json.SetObjectField(TEXT("dispatchWindow"), Window);
			const auto Legacy = MakeShared<FJsonObject>();
			TArray<TSharedPtr<FJsonValue>> Entries;
#if WITH_NIAGARA_GPU_PROFILER
			for (const auto& Pair : Groups)
			{
				Entries.Add(MakeShared<FJsonValueObject>(Pair.Value.Describe(Pair.Key, *Legacy)));
			}
#endif
			Json.SetObjectField(TEXT("dispatchMs"), Legacy);
			Json.SetArrayField(TEXT("dispatchGroups"), Entries);
		}

		TSharedRef<FJsonObject> BuildReport() const
		{
			const auto Json = MakeShared<FJsonObject>();
			Json->SetNumberField(TEXT("schemaVersion"), 1);
			Json->SetStringField(TEXT("systemPath"), SystemPath);
			Json->SetStringField(TEXT("baseRevision"), Revision);
			Json->SetBoolField(TEXT("savedBaseline"), !Revision.IsEmpty());
			if (Revision.IsEmpty()) { Json->SetStringField(TEXT("revisionNote"), TEXT("Transient or unsaved System. Content changes cannot be detected by package revision.")); }
			Json->SetStringField(TEXT("runId"), FGuid::NewGuid().ToString(EGuidFormats::Digits));
			if (!PairId.IsEmpty())
			{
				Json->SetStringField(TEXT("pairId"), PairId);
				Json->SetStringField(TEXT("pairRole"), PairRole);
			}
			Json->SetStringField(TEXT("createdUtc"), FDateTime::UtcNow().ToIso8601());
			Json->SetNumberField(TEXT("qualityLevel"), QualityLevel);
			Json->SetStringField(TEXT("scope"), TEXT("All worlds in this process for one exact system object; includes inactive GT/RT frames. Total includes GTOnly. GPU only includes reported simulation samples, not rendering."));
			Json->SetNumberField(TEXT("activeFrames"), Listener->ActiveFrames);
			Json->SetNumberField(TEXT("frames"), Listener->GTOnly.Values.Num());
			Json->SetObjectField(TEXT("instances"), Listener->Instances.Summarize());
			Json->SetObjectField(TEXT("gtOnlyMs"), Listener->GTOnly.Summarize());
			Json->SetObjectField(TEXT("gtIncludingConcurrentMs"), Listener->Total.Summarize());
			Json->SetObjectField(TEXT("activationMs"), Listener->Activation.Summarize());
			Json->SetObjectField(TEXT("waitMs"), Listener->Waits.Summarize());
			Json->SetObjectField(TEXT("rtMs"), Listener->Render.Summarize());
			// Keep the legacy counter separate from actual GPU frame results. Multiple
			// query frames can land together in the same ParticlePerfStats RT bucket.
			Json->SetStringField(TEXT("gpuSimulationSource"), TEXT("ParticlePerfStats RT readback buckets"));
			Listener->GPU.WriteTiming(*Json, TEXT("gpuSimulationMs"));
			if (!Json->HasTypedField<EJson::Object>(TEXT("gpuSimulationMs")))
			{
				Json->SetStringField(TEXT("gpuNote"), GPUUnavailable.IsEmpty()
					? TEXT("No nonzero per-system GPU counter. A unique instance and a component are required. Delayed queries may only appear in dispatchWindow.")
					: GPUUnavailable);
			}
			WriteDispatches(*Json);
			return Json;
		}

		bool WriteReport()
		{
			const auto Report = BuildReport();
			const FString File = VisualEffectAutoFlowReports::ReportRoot() / TEXT("Performance") / (Report->GetStringField(TEXT("runId")) + TEXT(".json"));
			Report->SetStringField(TEXT("reportFile"), File);
			return VisualEffectAutoFlowReports::WriteJson(File, Report) && FJsonSerializer::Serialize(Report, TJsonWriterFactory<>::Create(&Output));
		}
	};

	// A session owns one or two independently keyed listeners. Both are registered
	// in one GT call and released behind one RT fence before delivering either result.
	struct FSession
	{
		TArray<TSharedRef<FCapture>> Jobs;
		FRenderCommandFence Fence;
		FTSTicker::FDelegateHandle Ticker;
		FString Error;
		double Deadline = 0;
		bool bFinishing = false;

		void Detach()
		{
			if (bFinishing) { return; }
			bFinishing = true;
			for (const auto& Job : Jobs) { Job->Detach(); }
			Fence.BeginFence();
		}
	};

	static TSharedPtr<FSession> Active;

	static bool Advance(float)
	{
		const auto Session = Active;
		if (!Session) { return false; }
		if (!Session->bFinishing)
		{
			bool bWaiting = false;
			if (FPlatformTime::Seconds() > Session->Deadline) { Session->Error = TEXT("Performance capture timed out."); }
			for (const auto& Job : Session->Jobs)
			{
				const bool bComplete = Job->Listener->GTOnly.Values.Num() == Job->Frames;
				if (Job->Listener->bEnded && !bComplete) { Session->Error = TEXT("Particle perf stats were disabled during capture."); }
				else if (Job->QualityLevel != FNiagaraPlatformSet::GetQualityLevel()) { Session->Error = TEXT("Quality level changed during capture."); }
				else if (!bComplete || Job->AwaitReadback()) { bWaiting = true; }
			}
			if (bWaiting && Session->Error.IsEmpty()) { return true; }
			Session->Detach();
			return true;
		}
		if (!Session->Fence.IsFenceComplete()) { return true; }
		for (const auto& Job : Session->Jobs)
		{
			if (!Session->Error.IsEmpty()) { break; }
			if (!Job->Listener->ActiveFrames)
			{
				Session->Error = TEXT("No active instances. Start PIE or a realtime preview. ") + Job->SystemPath;
			}
			else if (!Job->Source.IsValid() || Job->Source->GetPathName() != Job->SystemPath || FVisualEffectAutoFlowPatch::GetBaseRevision(Job->Source.Get()) != Job->Revision)
			{
				Session->Error = TEXT("Asset changed during capture. ") + Job->SystemPath;
			}
		}
		for (const auto& Job : Session->Jobs)
		{
			if (!Session->Error.IsEmpty()) { break; }
			if (!Job->WriteReport()) { Session->Error = TEXT("Could not write performance report. ") + Job->SystemPath; }
		}
		Active.Reset();
		for (const auto& Job : Session->Jobs)
		{
			if (Session->Error.IsEmpty()) { Job->Result->SetValue(Job->Output); }
			else { Job->Result->SetError(Session->Error); }
		}
		return false;
	}

	static void Start(UNiagaraSystem* System, UVisualEffectAutoFlowAsyncPerformance* Result, int32 NumFrames, bool bCaptureDispatches,
		UNiagaraSystem* Candidate = nullptr, UVisualEffectAutoFlowAsyncPerformance* CandidateResult = nullptr, const FString& PairId = FString())
	{
		const bool bPaired = CandidateResult != nullptr;
		if (IsRunningCommandlet() || !IsValid(System) || Active || NumFrames < 1 || NumFrames > 1800 || !FParticlePerfStats::GetStatsEnabled()
			|| (bPaired && (!IsValid(Candidate) || Candidate == System || PairId.TrimStartAndEnd().IsEmpty())))
		{
			const FString Error = TEXT("Expected a ticking editor, a valid System, 1-1800 frames, enabled particle stats and no other AutoFlow capture. Pairs require distinct systems and a pair ID.");
			Result->SetError(Error);
			if (bPaired) { CandidateResult->SetError(Error); }
			return;
		}
		Active = MakeShared<FSession>();
		for (int32 Index = 0; Index < (bPaired ? 2 : 1); ++Index)
		{
			UNiagaraSystem* Asset = Index == 0 ? System : Candidate;
			const auto Job = MakeShared<FCapture>();
			Job->Source.Reset(Asset);
			Job->Result.Reset(Index == 0 ? Result : CandidateResult);
			Job->Frames = NumFrames;
			Job->QualityLevel = FNiagaraPlatformSet::GetQualityLevel();
			Job->Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(Asset);
			Job->SystemPath = Asset->GetPathName();
			Job->bRequestedDispatches = bCaptureDispatches;
			Job->PairId = PairId;
			Job->PairRole = Index == 0 ? TEXT("Baseline") : TEXT("Candidate");
			Active->Jobs.Add(Job);
		}
		for (const auto& Job : Active->Jobs) { Job->Prepare(); }
		Active->Deadline = FPlatformTime::Seconds() + 20.0 + NumFrames / 5.0;
		Active->Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&Advance));
	}
}
#endif

UVisualEffectAutoFlowAsyncPerformance* UVisualEffectAutoFlowToolset_Performance::CaptureSystemPerformance(UNiagaraSystem* System, int32 NumFrames, bool bCaptureDispatches)
{
	check(IsInGameThread());
	auto* Result = NewObject<UVisualEffectAutoFlowAsyncPerformance>();
#if WITH_PER_SYSTEM_PARTICLE_PERF_STATS
	VisualEffectAutoFlowPerformance::Start(System, Result, NumFrames, bCaptureDispatches);
#else
	Result->SetError(TEXT("This build has no per-system particle statistics."));
#endif
	return Result;
}

TPair<UVisualEffectAutoFlowAsyncPerformance*, UVisualEffectAutoFlowAsyncPerformance*> UVisualEffectAutoFlowToolset_Performance::CapturePairedSystems(
	UNiagaraSystem* Baseline, UNiagaraSystem* Candidate, int32 NumFrames, const FString& PairId, bool bDispatches)
{
	check(IsInGameThread());
	auto* BaselineResult = NewObject<UVisualEffectAutoFlowAsyncPerformance>();
	auto* CandidateResult = NewObject<UVisualEffectAutoFlowAsyncPerformance>();
#if WITH_PER_SYSTEM_PARTICLE_PERF_STATS
	VisualEffectAutoFlowPerformance::Start(Baseline, BaselineResult, NumFrames, bDispatches, Candidate, CandidateResult, PairId);
#else
	BaselineResult->SetError(TEXT("This build has no per-system particle statistics."));
	CandidateResult->SetError(TEXT("This build has no per-system particle statistics."));
#endif
	return { BaselineResult, CandidateResult };
}

bool UVisualEffectAutoFlowToolset_Performance::IsCapturing()
{
#if WITH_PER_SYSTEM_PARTICLE_PERF_STATS
	return VisualEffectAutoFlowPerformance::Active.IsValid();
#else
	return false;
#endif
}

void UVisualEffectAutoFlowToolset_Performance::StopCapture()
{
	check(IsInGameThread());
#if WITH_PER_SYSTEM_PARTICLE_PERF_STATS
	using namespace VisualEffectAutoFlowPerformance;
	if (Active)
	{
		FTSTicker::GetCoreTicker().RemoveTicker(Active->Ticker);
		Active->Detach();
		Active->Fence.Wait();
		Active.Reset();
	}
#endif
}
