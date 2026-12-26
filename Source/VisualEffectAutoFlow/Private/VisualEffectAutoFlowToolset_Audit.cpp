#include "VisualEffectAutoFlowToolset_Audit.h"

#include "Algo/Find.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Ticker.h"
#include "JsonObjectConverter.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "VisualEffectAutoFlowModule.h"
#include "VisualEffectAutoFlowSettings.h"
#include "VisualEffectAutoFlowToolset_Attributes.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "VisualEffectAutoFlowToolset_Scalability.h"
#include "VisualEffectAutoFlowToolset_Topology.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGPUSortInfo.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "UObject/StrongObjectPtr.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowToolset_Audit)

namespace UE::VisualEffectAutoFlow::Private
{
	struct FAuditRuleDef
	{
		const TCHAR* Id;
		EVisualEffectAutoFlowSeverity Severity;
		const TCHAR* Description;
	};

	const FAuditRuleDef AuditRules[] =
	{
		{ TEXT("NAF001"), EVisualEffectAutoFlowSeverity::High, TEXT("System has no Effect Type: no distance/instance culling or significance handling.") },
		{ TEXT("NAF002"), EVisualEffectAutoFlowSeverity::Medium, TEXT("Distance culling is off at one or more effect quality levels.") },
		{ TEXT("NAF003"), EVisualEffectAutoFlowSeverity::Medium, TEXT("Neither effect-type nor per-system instance cap is set at one or more quality levels.") },
		{ TEXT("NAF004"), EVisualEffectAutoFlowSeverity::Low, TEXT("Emitter spawns at or above LowQualityMaxSpawnCountScale at the lowest quality level.") },
		{ TEXT("NAF005"), EVisualEffectAutoFlowSeverity::High, TEXT("A script failed to compile.") },
		{ TEXT("NAF006"), EVisualEffectAutoFlowSeverity::Info, TEXT("A required VM or GPU executable cannot be verified in this context.") },
		{ TEXT("NAF007"), EVisualEffectAutoFlowSeverity::Medium, TEXT("CPU emitter pre-allocates more than CpuParticleCountThreshold particles; GPU candidate.") },
		{ TEXT("NAF008"), EVisualEffectAutoFlowSeverity::High, TEXT("GPU emitter has event handlers; Niagara events are CPU only.") },
		{ TEXT("NAF009"), EVisualEffectAutoFlowSeverity::Low, TEXT("GPU emitter requires persistent IDs (extra ID table cost).") },
		{ TEXT("NAF010"), EVisualEffectAutoFlowSeverity::Info, TEXT("GPU emitter simulates in local space; confirm it must follow the owner.") },
		{ TEXT("NAF011"), EVisualEffectAutoFlowSeverity::High, TEXT("GPU emitter uses dynamic bounds without system fixed bounds; GPU sims cannot compute dynamic bounds.") },
		{ TEXT("NAF012"), EVisualEffectAutoFlowSeverity::Low, TEXT("CPU emitter recomputes dynamic bounds every frame and the system has no fixed bounds.") },
		{ TEXT("NAF013"), EVisualEffectAutoFlowSeverity::Low, TEXT("Translucent sprite/mesh renderer without sorting: order artifacts and overdraw risk.") },
		{ TEXT("NAF014"), EVisualEffectAutoFlowSeverity::High, TEXT("Enabled renderer has no material.") },
		{ TEXT("NAF015"), EVisualEffectAutoFlowSeverity::Low, TEXT("Translucent renderers in different emitters share material and SortOrderHint; draw order is undefined.") },
		{ TEXT("NAF016"), EVisualEffectAutoFlowSeverity::Low, TEXT("Particle payload exceeds MaxBytesPerParticle.") },
		{ TEXT("NAF017"), EVisualEffectAutoFlowSeverity::Info, TEXT("Attributes are written but bound by no renderer.") },
		{ TEXT("NAF018"), EVisualEffectAutoFlowSeverity::Medium, TEXT("Renderer binds attributes missing from the data layout; it silently uses defaults.") },
		{ TEXT("NAF019"), EVisualEffectAutoFlowSeverity::Medium, TEXT("Warmup time exceeds MaxWarmupSeconds (cost paid on every activation).") },
		{ TEXT("NAF020"), EVisualEffectAutoFlowSeverity::Low, TEXT("Simulation stage iterates more than MaxSimStageIterations times per frame.") },
		{ TEXT("NAF021"), EVisualEffectAutoFlowSeverity::Low, TEXT("Trim Attributes is off; unused attributes stay in the particle payload.") },
		{ TEXT("NAF022"), EVisualEffectAutoFlowSeverity::Info, TEXT("Require Current Frame Data is on; disable for static or loosely attached systems.") },
		{ TEXT("NAF023"), EVisualEffectAutoFlowSeverity::Info, TEXT("Emitter is disabled but still part of the asset.") },
		{ TEXT("NAF024"), EVisualEffectAutoFlowSeverity::Info, TEXT("Effect type updates scalability continuously (most expensive frequency).") },
	};
}

TArray<FVisualEffectAutoFlowAuditRule> UVisualEffectAutoFlowToolset_Audit::GetAuditRules()
{
	TArray<FVisualEffectAutoFlowAuditRule> Rules;
	for (const UE::VisualEffectAutoFlow::Private::FAuditRuleDef& Def : UE::VisualEffectAutoFlow::Private::AuditRules)
	{
		FVisualEffectAutoFlowAuditRule& Rule = Rules.AddDefaulted_GetRef();
		Rule.RuleId = Def.Id;
		Rule.Severity = Def.Severity;
		Rule.Description = Def.Description;
	}
	return Rules;
}

FVisualEffectAutoFlowAuditReport UVisualEffectAutoFlowToolset_Audit::AuditSystem(UNiagaraSystem* System, EVisualEffectAutoFlowSeverity MinSeverity)
{
	if (!ValidateSystem(System))
	{
		return FVisualEffectAutoFlowAuditReport();
	}
	return RunAudit(*System, MinSeverity);
}

UVisualEffectAutoFlowAsyncBatchAuditResult* UVisualEffectAutoFlowToolset_Audit::AuditAssets(const FString& PackagePath, bool bRecursive, int32 MaxAssets, EVisualEffectAutoFlowSeverity MinSeverity)
{
	UVisualEffectAutoFlowAsyncBatchAuditResult* Result = NewObject<UVisualEffectAutoFlowAsyncBatchAuditResult>();
	if (!PackagePath.StartsWith(TEXT("/")))
	{
		Result->SetError(FString::Printf(TEXT("PackagePath '%s' must be a content path such as /Game/FX."), *PackagePath));
		return Result;
	}

	FARFilter Filter;
	Filter.PackagePaths.Add(FName(*PackagePath));
	Filter.bRecursivePaths = bRecursive;
	Filter.ClassPaths.Add(UNiagaraSystem::StaticClass()->GetClassPathName());

	TArray<FAssetData> Assets;
	IAssetRegistry::GetChecked().GetAssets(Filter, Assets);
	Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.GetSoftObjectPath().ToString() < B.GetSoftObjectPath().ToString(); });

	struct FBatchState
	{
		TArray<FAssetData> Assets;
		int32 NextIndex = 0;
		EVisualEffectAutoFlowSeverity MinSeverity = EVisualEffectAutoFlowSeverity::Low;
		FVisualEffectAutoFlowBatchAuditResult Summary;
		FVisualEffectAutoFlowAuditReportFile File;
	};
	TSharedRef<FBatchState> State = MakeShared<FBatchState>();
	State->Summary.PackagePath = PackagePath;
	State->Summary.NumAssetsFound = Assets.Num();
	State->Summary.NumSkipped = FMath::Max(0, Assets.Num() - MaxAssets);
	State->MinSeverity = MinSeverity;
	State->File.PackagePath = PackagePath;
	State->File.CreatedUtc = FDateTime::UtcNow().ToIso8601();
	State->File.Rules = GetAuditRules();
	Assets.SetNum(FMath::Min(Assets.Num(), FMath::Max(0, MaxAssets)));
	State->Assets = MoveTemp(Assets);

	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([State, StrongResult = TStrongObjectPtr<UVisualEffectAutoFlowAsyncBatchAuditResult>(Result)](float) -> bool
	{
		const int32 PerTick = GetDefault<UVisualEffectAutoFlowSettings>()->BatchAssetsPerTick;
		for (int32 Processed = 0; Processed < PerTick && State->NextIndex < State->Assets.Num(); ++Processed)
		{
			const FAssetData& Asset = State->Assets[State->NextIndex++];
			UNiagaraSystem* System = Cast<UNiagaraSystem>(Asset.GetAsset());
			if (System == nullptr)
			{
				State->Summary.FailedToLoad.Add(Asset.GetSoftObjectPath().ToString());
				continue;
			}

			if (System->HasOutstandingCompilationRequests(/*bIncludingGPUShaders*/ false))
			{
				System->WaitForCompilationComplete(/*bIncludingGPUShaders*/ false, /*bShowProgress*/ false);
			}
			// Translation can schedule new shaders after WaitForCompilationComplete gathers its GPU jobs.
			if (System->HasOutstandingCompilationRequests(/*bIncludingGPUShaders*/ true))
			{
				System->WaitForCompilationComplete(/*bIncludingGPUShaders*/ true, /*bShowProgress*/ false);
			}

			FVisualEffectAutoFlowAuditReport Report = RunAudit(*System, State->MinSeverity);
			++State->Summary.NumAudited;
			if (Report.Findings.Num() == 0)
			{
				continue;
			}

			FVisualEffectAutoFlowAuditSummary& Summary = State->Summary.Systems.AddDefaulted_GetRef();
			Summary.SystemPath = Report.SystemPath;
			Summary.NumHigh = Report.NumHigh;
			Summary.NumMedium = Report.NumMedium;
			Summary.NumLow = Report.NumLow;
			for (const FVisualEffectAutoFlowAuditFinding& Finding : Report.Findings)
			{
				if (Finding.Severity >= EVisualEffectAutoFlowSeverity::Medium)
				{
					Summary.TopRuleIds.AddUnique(Finding.RuleId);
				}
			}
			State->File.Reports.Add(MoveTemp(Report));
		}

		if (State->NextIndex < State->Assets.Num())
		{
			return true;
		}

		State->Summary.Systems.StableSort([](const FVisualEffectAutoFlowAuditSummary& A, const FVisualEffectAutoFlowAuditSummary& B)
		{
			return A.NumHigh != B.NumHigh ? A.NumHigh > B.NumHigh : (A.NumMedium != B.NumMedium ? A.NumMedium > B.NumMedium : A.NumLow > B.NumLow);
		});
		State->Summary.ReportFile = WriteReportFile(State->File);
		StrongResult->SetValue(State->Summary);
		return false;
	}));

	return Result;
}

FVisualEffectAutoFlowAuditReport UVisualEffectAutoFlowToolset_Audit::RunAudit(UNiagaraSystem& System, EVisualEffectAutoFlowSeverity MinSeverity)
{
	using namespace UE::VisualEffectAutoFlow::Private;
	const UVisualEffectAutoFlowSettings* Settings = GetDefault<UVisualEffectAutoFlowSettings>();

	FVisualEffectAutoFlowAuditReport Report;
	Report.SystemPath = System.GetPathName();

	auto AddFinding = [&Report, MinSeverity](const TCHAR* RuleId, const FString& EmitterName, int32 RendererIndex, const FString& Message, const FString& Suggestion)
	{
		const FAuditRuleDef* Def = Algo::FindByPredicate(AuditRules, [RuleId](const FAuditRuleDef& Rule) { return FCString::Strcmp(Rule.Id, RuleId) == 0; });
		check(Def);
		if (Def->Severity < MinSeverity)
		{
			return;
		}
		FVisualEffectAutoFlowAuditFinding& Finding = Report.Findings.AddDefaulted_GetRef();
		Finding.RuleId = RuleId;
		Finding.Severity = Def->Severity;
		Finding.EmitterName = EmitterName;
		Finding.RendererIndex = RendererIndex;
		Finding.Message = Message;
		Finding.Suggestion = Suggestion;
	};

	const UNiagaraEffectType* EffectType = System.GetEffectType();
	if (EffectType == nullptr)
	{
		AddFinding(TEXT("NAF001"), FString(), INDEX_NONE, TEXT("No Effect Type assigned."), TEXT("Assign the project effect type matching gameplay/environment and burst/looping usage."));
	}
	else
	{
		TArray<FString> NoDistanceLevels;
		TArray<FString> NoCapLevels;
		for (int32 QualityLevel = 0; QualityLevel < GetNumQualityLevels(); ++QualityLevel)
		{
			if (!System.GetScalabilityPlatformSet().IsEffectQualityEnabled(QualityLevel))
			{
				continue;
			}
			const FVisualEffectAutoFlowEffectiveScalability Effective = UVisualEffectAutoFlowToolset_Scalability::ResolveEffectiveScalability(System, QualityLevel);
			if (!Effective.System.bCullByDistance)
			{
				NoDistanceLevels.Add(Effective.QualityLevelName);
			}
			if (!Effective.System.bCullMaxInstanceCount && !Effective.System.bCullPerSystemMaxInstanceCount)
			{
				NoCapLevels.Add(Effective.QualityLevelName);
			}
		}
		if (NoDistanceLevels.Num() > 0)
		{
			AddFinding(TEXT("NAF002"), FString(), INDEX_NONE, FString::Printf(TEXT("No distance culling at quality levels: %s."), *FString::Join(NoDistanceLevels, TEXT(", "))), TEXT("Enable Cull By Distance in the effect type or a system scalability override."));
		}
		if (NoCapLevels.Num() > 0)
		{
			AddFinding(TEXT("NAF003"), FString(), INDEX_NONE, FString::Printf(TEXT("No instance cap at quality levels: %s."), *FString::Join(NoCapLevels, TEXT(", "))), TEXT("Set Max Instances / Max System Instances in the effect type or a system override."));
		}
		if (EffectType->UpdateFrequency == ENiagaraScalabilityUpdateFrequency::Continuous)
		{
			AddFinding(TEXT("NAF024"), FString(), INDEX_NONE, FString::Printf(TEXT("Effect type %s uses Continuous update frequency."), *EffectType->GetName()), TEXT("Use SpawnOnly or Low unless the effect must react to distance changes every frame."));
		}
	}

	if (System.GetWarmupTime() > Settings->MaxWarmupSeconds)
	{
		AddFinding(TEXT("NAF019"), FString(), INDEX_NONE, FString::Printf(TEXT("Warmup is %.2fs."), System.GetWarmupTime()), TEXT("Shorten warmup or bake the warmed-up state."));
	}
	if (!System.ShouldTrimAttributes())
	{
		AddFinding(TEXT("NAF021"), FString(), INDEX_NONE, TEXT("Trim Attributes is disabled."), TEXT("Enable Trim Attributes in the system properties."));
	}
	if (System.bRequireCurrentFrameData)
	{
		AddFinding(TEXT("NAF022"), FString(), INDEX_NONE, TEXT("Require Current Frame Data is enabled."), TEXT("Disable for systems that are static or loosely attached."));
	}

	const FVisualEffectAutoFlowCompileResult Compile = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(System);
	if (!Compile.bReady)
	{
		bool bReportedFailure = false;
		for (const FVisualEffectAutoFlowScriptCompiledInfo& Info : Compile.Scripts)
		{
			if (Info.bRequired && Info.Readiness == TEXT("Failed"))
			{
				bReportedFailure = true;
				AddFinding(TEXT("NAF005"), Info.EmitterName, INDEX_NONE, FString::Printf(TEXT("%s[%d] failed to compile."), *Info.ScriptUsage, Info.UsageIndex), TEXT("Inspect RecompileSystem diagnostics and GetStackIssues."));
			}
		}
		if (!bReportedFailure)
		{
			AddFinding(Compile.bHasErrors ? TEXT("NAF005") : TEXT("NAF006"), FString(), INDEX_NONE,
				FString::Printf(TEXT("Compilation state: %s."), *Compile.Readiness), TEXT("Inspect RecompileSystem diagnostics on a supported rendering RHI and re-run the audit."));
		}
	}

	TMap<FString, TArray<FString>> TranslucentSortKeys;
	for (int32 HandleIndex = 0; HandleIndex < System.GetEmitterHandles().Num(); ++HandleIndex)
	{
		const FNiagaraEmitterHandle& Handle = System.GetEmitterHandles()[HandleIndex];
		const FString EmitterName = Handle.GetName().ToString();
		if (!Handle.GetIsEnabled())
		{
			AddFinding(TEXT("NAF023"), EmitterName, INDEX_NONE, TEXT("Emitter is disabled."), TEXT("Remove it if it is no longer needed."));
			continue;
		}

		const FVersionedNiagaraEmitterData* EmitterData = Handle.GetEmitterMode() == ENiagaraEmitterMode::Standard ? Handle.GetEmitterData() : nullptr;
		if (EmitterData == nullptr)
		{
			continue;
		}

		const bool bGPU = EmitterData->SimTarget == ENiagaraSimTarget::GPUComputeSim;
		const bool bDynamicBounds = !System.bFixedBounds && EmitterData->CalculateBoundsMode == ENiagaraEmitterCalculateBoundMode::Dynamic;
		if (bGPU)
		{
			if (EmitterData->GetEventHandlers().Num() > 0)
			{
				AddFinding(TEXT("NAF008"), EmitterName, INDEX_NONE, FString::Printf(TEXT("%d event handler(s) on a GPU emitter."), EmitterData->GetEventHandlers().Num()), TEXT("Move event-driven logic to a CPU emitter or use Particle Attribute Reader / Data Channels."));
			}
			if (EmitterData->bRequiresPersistentIDs)
			{
				AddFinding(TEXT("NAF009"), EmitterName, INDEX_NONE, TEXT("Requires persistent IDs."), TEXT("Disable unless ribbons, attribute readers or IDs require it."));
			}
			if (EmitterData->bLocalSpace)
			{
				AddFinding(TEXT("NAF010"), EmitterName, INDEX_NONE, TEXT("GPU emitter in local space."), TEXT("Use world space unless particles must rigidly follow the owner."));
			}
			if (bDynamicBounds)
			{
				AddFinding(TEXT("NAF011"), EmitterName, INDEX_NONE, TEXT("GPU emitter with dynamic bounds and no system fixed bounds."), TEXT("Set fixed or programmable emitter bounds, or enable system fixed bounds."));
			}
		}
		else
		{
			const int32 PreAllocation = EmitterData->AllocationMode == EParticleAllocationMode::AutomaticEstimate ? 0 : EmitterData->PreAllocationCount;
			if (PreAllocation > Settings->CpuParticleCountThreshold)
			{
				AddFinding(TEXT("NAF007"), EmitterName, INDEX_NONE, FString::Printf(TEXT("CPU emitter pre-allocates %d particles."), PreAllocation), TEXT("Move to GPUComputeSim if no CPU-only feature (events, CPU DIs) is needed, or lower the count."));
			}
			if (bDynamicBounds)
			{
				AddFinding(TEXT("NAF012"), EmitterName, INDEX_NONE, TEXT("Dynamic bounds recomputed every frame."), TEXT("Use fixed bounds sized to the effect."));
			}
		}

		const FVisualEffectAutoFlowEmitterProfile Profile = UVisualEffectAutoFlowToolset_Topology::BuildEmitterProfile(System, HandleIndex);
		for (const FVisualEffectAutoFlowRendererInfo& Renderer : Profile.Renderers)
		{
			if (!Renderer.bEnabled)
			{
				continue;
			}

			bool bTranslucent = false;
			for (const FVisualEffectAutoFlowMaterialUse& Material : Renderer.Materials)
			{
				if (Material.Path == TEXT("<none>"))
				{
					AddFinding(TEXT("NAF014"), EmitterName, Renderer.Index, FString::Printf(TEXT("%s has no material."), *Renderer.ClassName), TEXT("Assign a material instance with the matching Niagara usage flag."));
				}
				else if (Material.bTranslucent)
				{
					bTranslucent = true;
					TranslucentSortKeys.FindOrAdd(FString::Printf(TEXT("%s|%d"), *Material.Path, Renderer.SortOrderHint)).AddUnique(EmitterName);
				}
			}

			if (bTranslucent && Renderer.SortMode == EnumToString(ENiagaraSortMode::None))
			{
				AddFinding(TEXT("NAF013"), EmitterName, Renderer.Index, FString::Printf(TEXT("%s: translucent material with SortMode None."), *Renderer.ClassName), TEXT("Use ViewDepth/ViewDistance sorting, or a masked material if partial transparency is not needed."));
			}
		}

		const FVisualEffectAutoFlowAttributeSet AttributeSet = UVisualEffectAutoFlowToolset_Attributes::BuildAttributeSet(System, HandleIndex);
		if (AttributeSet.bCompiledDataValid)
		{
			if (AttributeSet.BytesPerParticle > Settings->MaxBytesPerParticle)
			{
				AddFinding(TEXT("NAF016"), EmitterName, INDEX_NONE, FString::Printf(TEXT("%d bytes per particle (%d attributes)."), AttributeSet.BytesPerParticle, AttributeSet.Attributes.Num()), TEXT("Inspect GetAttributeFlow and drop or pack unused attributes."));
			}

			const FVisualEffectAutoFlowAttributeFlow Flow = UVisualEffectAutoFlowToolset_Attributes::BuildAttributeFlow(System, HandleIndex);
			if (Flow.WrittenButNotRendered.Num() > 0)
			{
				AddFinding(TEXT("NAF017"), EmitterName, INDEX_NONE, FString::Printf(TEXT("Written but not rendered: %s."), *FString::Join(Flow.WrittenButNotRendered, TEXT(", "))), TEXT("Confirm no module reads them (SearchScriptSource) before removing the writes."));
			}
			if (Flow.RenderedButMissing.Num() > 0)
			{
				AddFinding(TEXT("NAF018"), EmitterName, INDEX_NONE, FString::Printf(TEXT("Bound but missing: %s."), *FString::Join(Flow.RenderedButMissing, TEXT(", "))), TEXT("Write the attribute in a particle script or fix the renderer binding."));
			}
		}

		if (bGPU)
		{
			for (const FVisualEffectAutoFlowSimStageInfo& Stage : UVisualEffectAutoFlowToolset_Topology::BuildSimulationStages(*EmitterData))
			{
				if (Stage.bEnabled && Stage.bHasCompiledMetaData && Stage.NumIterationsBinding.IsEmpty() && Stage.NumIterations > Settings->MaxSimStageIterations)
				{
					AddFinding(TEXT("NAF020"), EmitterName, INDEX_NONE, FString::Printf(TEXT("Simulation stage '%s' runs %d iterations per frame."), *Stage.Name, Stage.NumIterations), TEXT("Lower the iteration count or lower the grid resolution."));
				}
			}
		}
	}

	for (const TPair<FString, TArray<FString>>& Pair : TranslucentSortKeys)
	{
		if (Pair.Value.Num() > 1)
		{
			AddFinding(TEXT("NAF015"), FString(), INDEX_NONE, FString::Printf(TEXT("Emitters %s share material/SortOrderHint '%s'."), *FString::Join(Pair.Value, TEXT(", ")), *Pair.Key), TEXT("Give each emitter a distinct Sort Order Hint."));
		}
	}

	if (EffectType != nullptr && GetNumQualityLevels() > 0)
	{
		const FVisualEffectAutoFlowEffectiveScalability Lowest = UVisualEffectAutoFlowToolset_Scalability::ResolveEffectiveScalability(System, 0);
		if (Lowest.bSystemEnabledAtQuality)
		{
			for (const FVisualEffectAutoFlowEmitterEffectiveScalability& Emitter : Lowest.Emitters)
			{
				const float Scale = Emitter.bScaleSpawnCount ? Emitter.SpawnCountScale : 1.0f;
				if (Emitter.bEnabledAtQuality && Scale >= Settings->LowQualityMaxSpawnCountScale)
				{
					AddFinding(TEXT("NAF004"), Emitter.EmitterName, INDEX_NONE, FString::Printf(TEXT("Spawn count scale %.3f at %s."), Scale, *Lowest.QualityLevelName), TEXT("Scale spawn count down in the effect type or an emitter scalability override, or gate the emitter off."));
				}
			}
		}
	}

	Report.Findings.StableSort([](const FVisualEffectAutoFlowAuditFinding& A, const FVisualEffectAutoFlowAuditFinding& B) { return A.Severity > B.Severity; });
	for (const FVisualEffectAutoFlowAuditFinding& Finding : Report.Findings)
	{
		switch (Finding.Severity)
		{
		case EVisualEffectAutoFlowSeverity::High: ++Report.NumHigh; break;
		case EVisualEffectAutoFlowSeverity::Medium: ++Report.NumMedium; break;
		case EVisualEffectAutoFlowSeverity::Low: ++Report.NumLow; break;
		default: ++Report.NumInfo; break;
		}
	}
	return Report;
}

FString UVisualEffectAutoFlowToolset_Audit::WriteReportFile(const FVisualEffectAutoFlowAuditReportFile& File)
{
	const FString Directory = FPaths::IsRelative(GetDefault<UVisualEffectAutoFlowSettings>()->ReportDirectory) ? FPaths::Combine(FPaths::ProjectSavedDir(), GetDefault<UVisualEffectAutoFlowSettings>()->ReportDirectory) : GetDefault<UVisualEffectAutoFlowSettings>()->ReportDirectory;
	const FString SafePath = FPaths::MakeValidFileName(File.PackagePath.Replace(TEXT("/"), TEXT("_")));
	const FString FilePath = FPaths::ConvertRelativePathToFull(FPaths::Combine(Directory, FString::Printf(TEXT("NiagaraAudit%s_%s.json"), *SafePath, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")))));

	FString Json;
	if (!FJsonObjectConverter::UStructToJsonObjectString(File, Json) || !FFileHelper::SaveStringToFile(Json, *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		// Runs from a ticker after the call returned; there is no script frame to raise into.
		UE_LOG(LogVisualEffectAutoFlow, Error, TEXT("Failed to write audit report to %s."), *FilePath);
		return FString();
	}
	return FilePath;
}
