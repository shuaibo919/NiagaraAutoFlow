#include "VisualEffectAutoFlowToolset_Compiled.h"

#include "Containers/Ticker.h"
#include "Misc/App.h"
#include "VisualEffectAutoFlowSettings.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowToolset_Compiled)

namespace UE::VisualEffectAutoFlow::Private
{
	static EVisualEffectAutoFlowCompileReadiness EvaluateExecutable(const UNiagaraScript& Script, bool bVmPending)
	{
		using EState = EVisualEffectAutoFlowCompileReadiness;
		const bool bGPU = Script.IsGPUScript();
		const ENiagaraScriptCompileStatus Status = Script.GetVMExecutableData().LastCompileStatus;
		// A pending translation may still expose the previous executable (including its errors).
		if (bVmPending)
		{
			return EState::Pending;
		}
		if (Status == ENiagaraScriptCompileStatus::NCS_Error)
		{
			return EState::Failed;
		}
		if (bGPU && (!FApp::CanEverRender() || !FNiagaraUtilities::AllowGPUParticles()))
		{
			return EState::Unsupported;
		}
		if (Script.IsScriptCompilationPending(bGPU))
		{
			return EState::Pending;
		}
		if (Status != ENiagaraScriptCompileStatus::NCS_UpToDate &&
			Status != ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings &&
			Status != ENiagaraScriptCompileStatus::NCS_ComputeUpToDateWithWarnings)
		{
			return EState::Unknown;
		}
		if (!Script.DidScriptCompilationSucceed(bGPU))
		{
			const FNiagaraShaderScript* Shader = bGPU ? Script.GetRenderThreadScript() : nullptr;
			return Shader && !Shader->GetCompileErrors().IsEmpty() ? EState::Failed : EState::Unknown;
		}
		return Script.IsReadyToRun(bGPU ? ENiagaraSimTarget::GPUComputeSim : ENiagaraSimTarget::CPUSim)
			? EState::Ready : EState::Failed;
	}
}

FVisualEffectAutoFlowCompileResult UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(const UNiagaraSystem& System)
{
	using EState = EVisualEffectAutoFlowCompileReadiness;
	FVisualEffectAutoFlowCompileResult Result;
	Result.SystemPath = System.GetPathName();
	const bool bVmPending = System.HasOutstandingCompilationRequests(false);
	EState Overall = System.HasOutstandingCompilationRequests(true) ? EState::Pending : EState::Ready;
	auto Report = [&Result, &Overall](EState State, FString Message)
	{
		Overall = FMath::Max(Overall, State);
		Result.Diagnostics.Add(MoveTemp(Message));
	};

	// GatherScriptSlots omits null scripts. Check mandatory slots independently so missing
	// data cannot turn an incomplete context into a successful validation.
	if (!System.GetSystemSpawnScript() || !System.GetSystemUpdateScript() || System.GetEmitterHandles().IsEmpty())
	{
		Report(EState::Failed, TEXT("Missing system spawn/update script or no emitter handles."));
	}
	TMap<FString, const FNiagaraEmitterHandle*> Handles;
	for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
	{
		const FString Name = Handle.GetName().ToString();
		Handles.Add(Name, &Handle);
		if (!Handle.GetIsEnabled())
		{
			continue;
		}
		if (Handle.GetEmitterMode() == ENiagaraEmitterMode::Stateless)
		{
			if (!Handle.GetStatelessEmitter())
			{
				Report(EState::Failed, Name + TEXT(": missing stateless emitter."));
			}
			continue;
		}
		const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
		if (!Data || !Data->SpawnScriptProps.Script || !Data->UpdateScriptProps.Script)
		{
			Report(EState::Failed, Name + TEXT(": missing standard emitter data or particle spawn/update script."));
		}
		if (Data && Data->SimTarget == ENiagaraSimTarget::GPUComputeSim)
		{
			++Result.NumRequiredGpuScripts;
			if (!Data->GetEventHandlers().IsEmpty())
			{
				Report(EState::Unsupported, Name + TEXT(": GPU event handlers are unsupported."));
			}
		}
		else if (Data && Data->GetEventHandlers().ContainsByPredicate([](const FNiagaraEventScriptProperties& Handler) { return !Handler.Script; }))
		{
			Report(EState::Failed, Name + TEXT(": missing event handler script."));
		}
	}

	int32 NumGpuSlots = 0;
	TArray<FVisualEffectAutoFlowScriptSlot> Slots;
	GatherScriptSlots(System, Slots);
	for (const FVisualEffectAutoFlowScriptSlot& Slot : Slots)
	{
		FVisualEffectAutoFlowScriptCompiledInfo& Info = Result.Scripts.Add_GetRef(BuildCompiledInfo(Slot));
		const FNiagaraEmitterHandle* Handle = Handles.FindRef(Slot.EmitterName);
		const FVersionedNiagaraEmitterData* Data = Handle ? Handle->GetEmitterData() : nullptr;
		if (Handle)
		{
			Info.EmitterHandleId = Handle->GetId().ToString(EGuidFormats::DigitsWithHyphens);
		}
		// The GPU compute executable includes particle spawn, update and simulation stages.
		Info.bRequired = Slot.EmitterName.IsEmpty() || (Data && Handle->GetIsEnabled() &&
			(Info.bIsGPUScript == (Data->SimTarget == ENiagaraSimTarget::GPUComputeSim)));
		const EState State = Info.bRequired ? UE::VisualEffectAutoFlow::Private::EvaluateExecutable(*Slot.Script, bVmPending) : EState::NotRequested;
		Info.Readiness = EnumToString(State);
		if (!Info.bRequired)
		{
			continue;
		}
		NumGpuSlots += Info.bIsGPUScript ? 1 : 0;
		if (Info.bIsGPUScript && (State == EState::Ready || State == EState::Failed))
		{
			++Result.NumCheckedGpuScripts;
		}
		const FString Prefix = FString::Printf(TEXT("%s/%s[%d]: "), Slot.EmitterName.IsEmpty() ? TEXT("System") : *Slot.EmitterName, *Slot.ScriptUsage, Slot.UsageIndex);
		if (State != EState::Ready)
		{
			Report(State, Prefix + Info.Readiness + (State == EState::Unsupported ? TEXT(" (enable GPU particles on a rendering RHI).") : TEXT(".")));
		}
		if (State != EState::Pending)
		{
			for (const FNiagaraCompileEvent& Event : Slot.Script->GetVMExecutableData().LastCompileEvents)
			{
				Result.Diagnostics.Add(Prefix + Event.Message);
			}
			if (Info.bIsGPUScript && State == EState::Failed)
			{
				if (const FNiagaraShaderScript* Shader = Slot.Script->GetRenderThreadScript())
				{
					for (const FString& ErrorText : Shader->GetCompileErrors())
					{
						Result.Diagnostics.Add(Prefix + ErrorText);
					}
				}
			}
		}
	}
	if (NumGpuSlots != Result.NumRequiredGpuScripts)
	{
		Report(EState::Failed, FString::Printf(TEXT("Expected %d GPU compute scripts but found %d."), Result.NumRequiredGpuScripts, NumGpuSlots));
	}
	Result.Readiness = EnumToString(Overall);
	Result.bReady = Overall == EState::Ready;
	Result.bHasErrors = Overall == EState::Failed;
	return Result;
}

UVisualEffectAutoFlowAsyncCompileResult* UVisualEffectAutoFlowToolset_Compiled::RecompileSystem(UNiagaraSystem* System)
{
	UVisualEffectAutoFlowAsyncCompileResult* Result = NewObject<UVisualEffectAutoFlowAsyncCompileResult>();
	if (System == nullptr)
	{
		Result->SetError(TEXT("System was null."));
		return Result;
	}

	const double StartTime = FPlatformTime::Seconds();
	System->RequestCompile(/*bForce*/ true);

	RunWhenCompileComplete(System, [StrongResult = TStrongObjectPtr<UVisualEffectAutoFlowAsyncCompileResult>(Result), StartTime](UNiagaraSystem* LiveSystem, const FString& WaitError)
	{
		if (!WaitError.IsEmpty())
		{
			StrongResult->SetError(WaitError);
			return;
		}

		FVisualEffectAutoFlowCompileResult Value = EvaluateCompilation(*LiveSystem);
		Value.ElapsedSeconds = static_cast<float>(FPlatformTime::Seconds() - StartTime);
		StrongResult->SetValue(Value);
	});

	return Result;
}

TArray<FVisualEffectAutoFlowScriptCompiledInfo> UVisualEffectAutoFlowToolset_Compiled::GetCompiledScripts(UNiagaraSystem* System, FName EmitterName)
{
	TArray<FVisualEffectAutoFlowScriptCompiledInfo> Result;
	if (!ValidateSystem(System))
	{
		return Result;
	}
	if (!EmitterName.IsNone() && FindEmitterHandle(*System, EmitterName) == nullptr)
	{
		return Result;
	}

	Result = EvaluateCompilation(*System).Scripts;
	if (!EmitterName.IsNone())
	{
		Result.RemoveAll([Name = EmitterName.ToString()](const FVisualEffectAutoFlowScriptCompiledInfo& Info) { return Info.EmitterName != Name; });
	}
	return Result;
}

FVisualEffectAutoFlowSourcePage UVisualEffectAutoFlowToolset_Compiled::GetScriptSource(UNiagaraSystem* System, FName EmitterName, const FString& ScriptUsage, int32 UsageIndex, EVisualEffectAutoFlowSourceKind SourceKind, int32 Offset, int32 MaxChars)
{
	FVisualEffectAutoFlowSourcePage Page;
	if (!ValidateSystem(System))
	{
		return Page;
	}

	TArray<FVisualEffectAutoFlowScriptSlot> Slots;
	GatherScriptSlots(*System, Slots);
	const FVisualEffectAutoFlowScriptSlot* Slot = FindScriptSlot(Slots, EmitterName, ScriptUsage, UsageIndex);
	if (Slot == nullptr)
	{
		return Page;
	}

	EVisualEffectAutoFlowSourceKind ResolvedKind = SourceKind;
	const FString* Source = GetSourceText(*Slot, SourceKind, ResolvedKind);
	Page.SourceKind = EnumToString(ResolvedKind);
	if (Source == nullptr)
	{
		Page.Hint = FString::Printf(TEXT("%s does not exist for %s. GPU HLSL only exists on ParticleGPUComputeScript; CPU HLSL and VMAssembly only on non-GPU scripts."), *Page.SourceKind, *Slot->ScriptUsage);
		return Page;
	}
	if (Source->IsEmpty())
	{
		Page.Hint = TEXT("Source is empty: translations are transient and not loaded from DDC. Call RecompileSystem on this system first, then retry.");
		return Page;
	}

	const int32 PageChars = MaxChars > 0 ? MaxChars : GetDefault<UVisualEffectAutoFlowSettings>()->DefaultSourcePageChars;
	Page.TotalChars = Source->Len();
	Page.Offset = FMath::Clamp(Offset, 0, Page.TotalChars);
	Page.Text = Source->Mid(Page.Offset, PageChars);
	Page.bHasMore = Page.Offset + Page.Text.Len() < Page.TotalChars;
	return Page;
}

TArray<FVisualEffectAutoFlowSourceMatch> UVisualEffectAutoFlowToolset_Compiled::SearchScriptSource(UNiagaraSystem* System, FName EmitterName, const FString& Pattern, EVisualEffectAutoFlowSourceKind SourceKind, int32 MaxMatches)
{
	TArray<FVisualEffectAutoFlowSourceMatch> Matches;
	if (!ValidateSystem(System))
	{
		return Matches;
	}
	if (Pattern.IsEmpty())
	{
		Error(TEXT("Pattern must not be empty."));
		return Matches;
	}
	if (!EmitterName.IsNone() && FindEmitterHandle(*System, EmitterName) == nullptr)
	{
		return Matches;
	}

	TArray<FVisualEffectAutoFlowScriptSlot> Slots;
	GatherScriptSlots(*System, Slots);

	bool bAnySourceAvailable = false;
	for (const FVisualEffectAutoFlowScriptSlot& Slot : Slots)
	{
		if (!EmitterName.IsNone() && Slot.EmitterName != EmitterName.ToString())
		{
			continue;
		}

		EVisualEffectAutoFlowSourceKind ResolvedKind = SourceKind;
		const FString* Source = GetSourceText(Slot, SourceKind, ResolvedKind);
		if (Source == nullptr || Source->IsEmpty())
		{
			continue;
		}
		bAnySourceAvailable = true;

		TArray<FString> Lines;
		Source->ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
		for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
		{
			if (!Lines[LineIndex].Contains(Pattern, ESearchCase::IgnoreCase))
			{
				continue;
			}

			FVisualEffectAutoFlowSourceMatch& Match = Matches.AddDefaulted_GetRef();
			Match.EmitterName = Slot.EmitterName;
			Match.ScriptUsage = Slot.ScriptUsage;
			Match.UsageIndex = Slot.UsageIndex;
			Match.SourceKind = EnumToString(ResolvedKind);
			Match.Line = LineIndex;
			Match.LineText = Lines[LineIndex].TrimStartAndEnd();
			if (Matches.Num() >= MaxMatches)
			{
				return Matches;
			}
		}
	}

	if (!bAnySourceAvailable)
	{
		Error(TEXT("No translated source is available for the selected scripts. Call RecompileSystem on this system first, then retry."));
	}
	return Matches;
}

FVisualEffectAutoFlowScriptCompiledInfo UVisualEffectAutoFlowToolset_Compiled::BuildCompiledInfo(const FVisualEffectAutoFlowScriptSlot& Slot)
{
	check(Slot.Script);

	FVisualEffectAutoFlowScriptCompiledInfo Info;
	Info.EmitterName = Slot.EmitterName;
	Info.ScriptUsage = Slot.ScriptUsage;
	Info.UsageIndex = Slot.UsageIndex;
	Info.UsageId = Slot.Script->GetUsageId().ToString(EGuidFormats::DigitsWithHyphens);
	Info.bIsGPUScript = Slot.Script->IsGPUScript();

	const FNiagaraVMExecutableData& ExeData = Slot.Script->GetVMExecutableData();
	Info.CompileStatus = EnumToString(ExeData.LastCompileStatus);
	Info.ByteCodeBytes = ExeData.ByteCode.GetLength();
	Info.NumTempRegisters = ExeData.NumTempRegisters;
	Info.NumAttributes = ExeData.Attributes.Num();
	Info.NumExternalFunctionCalls = ExeData.CalledVMExternalFunctions.Num();
	Info.NumSimulationStages = ExeData.SimulationStageMetaData.Num();

#if WITH_EDITORONLY_DATA
	Info.LastOpCount = static_cast<int32>(ExeData.LastOpCount);
	Info.CpuHlslChars = ExeData.LastHlslTranslation.Len();
	Info.GpuHlslChars = ExeData.LastHlslTranslationGPU.Len();
	Info.VMAssemblyChars = ExeData.LastAssemblyTranslation.Len();
	Info.ParameterCollections = ExeData.ParameterCollectionPaths;

	for (const FNiagaraVariableBase& Attribute : ExeData.AttributesWritten)
	{
		Info.AttributesWritten.Add(NormalizeAttributeName(Attribute.GetName().ToString()));
	}

	for (const FNiagaraScriptDataInterfaceCompileInfo& DIInfo : ExeData.DataInterfaceInfo)
	{
		FVisualEffectAutoFlowDataInterfaceUse& Use = Info.DataInterfaces.AddDefaulted_GetRef();
		Use.Name = DIInfo.Name.ToString();
		const UClass* DIClass = DIInfo.Type.GetClass();
		Use.ClassName = DIClass ? DIClass->GetName() : DIInfo.Type.GetName();
	}
#endif

	return Info;
}

void UVisualEffectAutoFlowToolset_Compiled::RunWhenCompileComplete(UNiagaraSystem* System, TFunction<void(UNiagaraSystem*, const FString&)>&& OnDone)
{
	check(System);

	// Poll rather than bind OnSystemCompiled so a cancelled compile cannot leave the result hanging; flushing also kicks deferred requests.
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakSystem = TWeakObjectPtr<UNiagaraSystem>(System), Callback = MoveTemp(OnDone), StartTime = FPlatformTime::Seconds()](float) mutable -> bool
	{
		UNiagaraSystem* LiveSystem = WeakSystem.Get();
		if (LiveSystem == nullptr)
		{
			Callback(nullptr, TEXT("System was destroyed before the compile completed."));
			return false;
		}

		LiveSystem->PollForCompilationComplete(/*bFlushRequestCompile*/ true);
		if (LiveSystem->HasOutstandingCompilationRequests(/*bIncludingGPUShaders*/ true))
		{
			const float Timeout = GetDefault<UVisualEffectAutoFlowSettings>()->CompileWaitTimeoutSeconds;
			if (FPlatformTime::Seconds() - StartTime > Timeout)
			{
				Callback(LiveSystem, FString::Printf(TEXT("Timed out after %.0f seconds waiting for the Niagara System compile."), Timeout));
				return false;
			}
			return true;
		}

		Callback(LiveSystem, FString());
		return false;
	}));
}

const FString* UVisualEffectAutoFlowToolset_Compiled::GetSourceText(const FVisualEffectAutoFlowScriptSlot& Slot, EVisualEffectAutoFlowSourceKind SourceKind, EVisualEffectAutoFlowSourceKind& OutResolvedKind)
{
	const bool bIsGPUScript = Slot.Script->IsGPUScript();
	OutResolvedKind = SourceKind == EVisualEffectAutoFlowSourceKind::Auto ? (bIsGPUScript ? EVisualEffectAutoFlowSourceKind::GpuHlsl : EVisualEffectAutoFlowSourceKind::CpuHlsl) : SourceKind;

#if WITH_EDITORONLY_DATA
	const FNiagaraVMExecutableData& ExeData = Slot.Script->GetVMExecutableData();
	switch (OutResolvedKind)
	{
	case EVisualEffectAutoFlowSourceKind::GpuHlsl:
		return bIsGPUScript ? &ExeData.LastHlslTranslationGPU : nullptr;
	case EVisualEffectAutoFlowSourceKind::CpuHlsl:
		return bIsGPUScript ? nullptr : &ExeData.LastHlslTranslation;
	case EVisualEffectAutoFlowSourceKind::VMAssembly:
		return bIsGPUScript ? nullptr : &ExeData.LastAssemblyTranslation;
	default:
		break;
	}
#endif
	return nullptr;
}
