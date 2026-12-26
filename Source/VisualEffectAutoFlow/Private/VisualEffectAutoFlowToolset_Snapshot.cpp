#include "VisualEffectAutoFlowToolset_Snapshot.h"

#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "JsonObjectConverter.h"
#include "Materials/MaterialInterface.h"
#include "Misc/EngineVersion.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowSettings.h"
#include "VisualEffectAutoFlowToolset_Attributes.h"
#include "VisualEffectAutoFlowToolset_Audit.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "VisualEffectAutoFlowToolset_Scalability.h"
#include "VisualEffectAutoFlowToolset_Topology.h"
#include "NiagaraDataInterface.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraPlatformSet.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "NiagaraUserRedirectionParameterStore.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowToolset_Snapshot)

namespace UE::VisualEffectAutoFlow::Snapshot
{
	using FValueList = TArray<TSharedPtr<FJsonValue>>;
	using FObject = TSharedRef<FJsonObject>;

	static FString FormatId(const FGuid& Id)
	{
		return Id.ToString(EGuidFormats::DigitsWithHyphens);
	}

	// Reuse the reflected tool result types so the interactive and commandlet views cannot drift.
	template<typename T>
	static FObject Describe(const T& Value)
	{
		FObject Json = MakeShared<FJsonObject>();
		if (!FJsonObjectConverter::UStructToJsonObject(T::StaticStruct(), &Value, Json, 0, 0))
		{
			Json->SetStringField(TEXT("serializationError"), T::StaticStruct()->GetName());
		}
		return Json;
	}

	static FValueList UserParameters(const FNiagaraUserRedirectionParameterStore& Store)
	{
		FValueList Result;
		// The redirected key list strips the User namespace and may contain stale values.
		for (const FNiagaraVariableWithOffset& Parameter : Store.ReadParameterVariables())
		{
			const FNiagaraTypeDefinition& Type = Parameter.GetType();
			FObject Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("name"), Parameter.GetName().ToString());
			Entry->SetStringField(TEXT("typeName"), Type.GetName());
			if (Type.IsValid() && Type.IsUObject())
			{
				const UObject* Object = Type.IsDataInterface() ? static_cast<const UObject*>(Store.GetDataInterface(Parameter.Offset)) : Store.GetUObject(Parameter.Offset).Get();
				Entry->SetStringField(TEXT("objectPath"), Object ? Object->GetPathName() : FString());
			}
			else if (Type == FNiagaraTypeDefinition::GetPositionDef())
			{
				if (const FVector* Position = Store.GetPositionParameterValue(Parameter.GetName()))
				{
					Entry->SetStringField(TEXT("defaultText"), Position->ToString());
				}
			}
			else if (Type.IsValid() && Parameter.Offset >= 0 && Parameter.Offset + Type.GetSize() <= Store.GetParameterDataArray().Num())
			{
				if (Type == FNiagaraTypeDefinition::GetFloatDef())
				{
					const float Value = Store.GetParameterValueFromOffset<float>(Parameter.Offset);
					if (FMath::IsFinite(Value))
					{
						Entry->SetNumberField(TEXT("defaultValue"), Value);
					}
				}
				else if (Type == FNiagaraTypeDefinition::GetIntDef())
				{
					Entry->SetNumberField(TEXT("defaultValue"), Store.GetParameterValueFromOffset<int32>(Parameter.Offset));
				}
				else if (Type == FNiagaraTypeDefinition::GetBoolDef())
				{
					Entry->SetBoolField(TEXT("defaultValue"), Store.GetParameterValueFromOffset<FNiagaraBool>(Parameter.Offset).GetValue());
				}
				else if (Type == FNiagaraTypeDefinition::GetVec2Def() || Type == FNiagaraTypeDefinition::GetVec3Def() ||
					Type == FNiagaraTypeDefinition::GetVec4Def() || Type == FNiagaraTypeDefinition::GetColorDef() || Type == FNiagaraTypeDefinition::GetQuatDef() || Type.IsEnum())
				{
					Entry->SetStringField(TEXT("defaultText"), Type.ToString(Store.GetParameterData(Parameter)).TrimEnd());
				}
			}
			Result.Add(MakeShared<FJsonValueObject>(Entry));
		}
		return Result;
	}

	static FObject GraphSummary(const UNiagaraScriptSourceBase* SourceBase)
	{
		FObject Summary = MakeShared<FJsonObject>();
		const UNiagaraScriptSource* Source = Cast<UNiagaraScriptSource>(SourceBase);
		const UNiagaraGraph* Graph = Source ? Source->NodeGraph.Get() : nullptr;
		Summary->SetBoolField(TEXT("available"), Graph != nullptr);
		if (!Graph)
		{
			return Summary;
		}

		Summary->SetStringField(TEXT("changeId"), FormatId(Graph->GetChangeID()));
		// The output nodes include emitter spawn/update and simulation stages, which need not
		// have their own VM executables. Traverse authored branches without resolving switches.
		TArray<UNiagaraNodeOutput*> Outputs;
		Graph->GetNodesOfClass(Outputs);
		FValueList Stacks;
		for (const UNiagaraNodeOutput* Output : Outputs)
		{
			FObject Stack = MakeShared<FJsonObject>();
			Stack->SetStringField(TEXT("usage"), UVisualEffectAutoFlowToolset::EnumToString(Output->GetUsage()));
			Stack->SetStringField(TEXT("usageId"), FormatId(Output->GetUsageId()));
			TArray<UNiagaraNode*> Nodes;
			Graph->BuildTraversal(Nodes, Output->GetUsage(), Output->GetUsageId());
			FValueList Calls;
			for (const UNiagaraNode* Node : Nodes)
			{
				if (const UNiagaraNodeFunctionCall* Call = Cast<UNiagaraNodeFunctionCall>(Node))
				{
					FObject Item = MakeShared<FJsonObject>();
					Item->SetStringField(TEXT("nodeGuid"), FormatId(Call->NodeGuid));
					Item->SetStringField(TEXT("name"), Call->GetFunctionName());
					Item->SetBoolField(TEXT("enabled"), Call->IsNodeEnabled());
					Item->SetStringField(TEXT("nodeClass"), Call->GetClass()->GetName());
					if (Call->FunctionScript)
					{
						Item->SetStringField(TEXT("scriptPath"), Call->FunctionScript->GetPathName());
						Item->SetStringField(TEXT("selectedVersion"), FormatId(Call->SelectedScriptVersion));
					}
					Calls.Add(MakeShared<FJsonValueObject>(Item));
				}
			}
			Stack->SetArrayField(TEXT("calls"), MoveTemp(Calls));
			Stacks.Add(MakeShared<FJsonValueObject>(Stack));
		}
		Summary->SetArrayField(TEXT("stacks"), MoveTemp(Stacks));
		return Summary;
	}

	static void RecordCVars(const FNiagaraPlatformSet& Platforms, FJsonObject& CVars)
	{
		for (const FNiagaraPlatformSetCVarCondition& Condition : Platforms.CVarConditions)
		{
			const FString Name = Condition.CVarName.ToString();
			const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(*Name);
			if (Variable && (Variable->IsVariableBool() || Variable->IsVariableInt() || Variable->IsVariableFloat()))
			{
				CVars.SetStringField(Name, Variable->GetString());
			}
			else
			{
				CVars.SetField(Name, MakeShared<FJsonValueNull>());
			}
		}
	}

	static FObject ActiveScalability(UNiagaraSystem& System, const FObject& CVars)
	{
		const UDeviceProfileManager& Manager = UDeviceProfileManager::Get();
		FObject Active = MakeShared<FJsonObject>();
		Active->SetStringField(TEXT("deviceProfile"), GetNameSafe(Manager.GetActiveProfile()));
		if (const UDeviceProfile* Preview = Manager.GetPreviewDeviceProfile())
		{
			Active->SetStringField(TEXT("previewDeviceProfile"), Preview->GetName());
		}
		Active->SetNumberField(TEXT("qualityLevel"), FNiagaraPlatformSet::GetQualityLevel());
		Active->SetBoolField(TEXT("systemAllowed"), System.IsAllowedByScalability());
		Active->SetBoolField(TEXT("allowCullingForLocalPlayers"), System.AllowScalabilityForLocalPlayerFX());
		// The engine's cached settings already incorporate the first matching override and distance floor.
		FObject Settings = Describe(System.GetScalabilitySettings());
		Settings->RemoveField(TEXT("platforms"));
		Active->SetObjectField(TEXT("system"), Settings);
		RecordCVars(System.GetScalabilityPlatformSet(), *CVars);
		if (UNiagaraEffectType* Type = System.GetEffectType())
		{
			Type->ForEachPlatformSet([&CVars](const FNiagaraPlatformSet& Platforms) { RecordCVars(Platforms, *CVars); });
			Active->SetStringField(TEXT("updateFrequency"), UVisualEffectAutoFlowToolset::EnumToString(Type->UpdateFrequency));
			Active->SetStringField(TEXT("cullReaction"), UVisualEffectAutoFlowToolset::EnumToString(Type->CullReaction));
			Active->SetStringField(TEXT("significanceHandler"), GetNameSafe(Type->GetSignificanceHandler()));
		}
		int32 AppliedOverride = INDEX_NONE;
		const auto& Overrides = System.GetScalabilityOverrides().Overrides;
		for (int32 Index = 0; Index < Overrides.Num(); ++Index)
		{
			RecordCVars(Overrides[Index].Platforms, *CVars);
			if (AppliedOverride == INDEX_NONE && System.GetOverrideScalabilitySettings() && Overrides[Index].Platforms.IsActive())
			{
				AppliedOverride = Index;
			}
		}
		Active->SetNumberField(TEXT("systemOverrideIndex"), AppliedOverride);
		for (const TCHAR* Name : { TEXT("fx.Budget.Enabled"), TEXT("fx.Budget.EnabledInEditor"), TEXT("fx.Budget.GameThread"),
			TEXT("fx.Budget.GameThreadConcurrent"), TEXT("fx.Budget.RenderThread"), TEXT("fx.Niagara.UseGlobalFXBudget"),
			TEXT("fx.Niagara.Scalability.GlobalBudgetCulling"), TEXT("fx.Niagara.Scalability.MinMaxDistance"), TEXT("fx.Niagara.QualityLevel") })
		{
			if (const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
			{
				CVars->SetStringField(Name, Variable->GetString());
			}
		}
		Active->SetObjectField(TEXT("cvars"), CVars);
		return Active;
	}

	static FValueList StageSummary(const FVersionedNiagaraEmitterData& Data)
	{
		FValueList Result;
		for (const FVisualEffectAutoFlowSimStageInfo& Info : UVisualEffectAutoFlowToolset_Topology::BuildSimulationStages(Data))
		{
			const UNiagaraSimulationStageBase* Stage = Data.GetSimulationStages()[Info.Index];
			FObject Entry = Info.bHasCompiledMetaData ? Describe(Info) : MakeShared<FJsonObject>();
			if (!Info.bHasCompiledMetaData)
			{
				// Don't report the DTO's default dispatch dimensions or iteration count as observations.
				Entry->SetNumberField(TEXT("index"), Info.Index);
				Entry->SetStringField(TEXT("name"), Info.Name);
				Entry->SetStringField(TEXT("stageClass"), Info.StageClass);
				Entry->SetBoolField(TEXT("bEnabled"), Info.bEnabled);
				Entry->SetBoolField(TEXT("bHasCompiledMetaData"), false);
			}
			if (Stage->Script)
			{
				Entry->SetStringField(TEXT("usageId"), FormatId(Stage->Script->GetUsageId()));
			}
			if (const UNiagaraSimulationStageGeneric* Generic = Cast<UNiagaraSimulationStageGeneric>(Stage))
			{
				if (Generic->NumIterations.GetDefaultValueArray().Num() == sizeof(int32))
				{
					Entry->SetNumberField(TEXT("authoredIterations"), Generic->NumIterations.GetDefaultValue<int32>());
				}
				if (!Generic->NumIterations.ResolvedParameter.GetName().IsNone())
				{
					Entry->SetStringField(TEXT("iterationBinding"), Generic->NumIterations.ResolvedParameter.GetName().ToString());
				}
			}
			Result.Add(MakeShared<FJsonValueObject>(Entry));
		}
		return Result;
	}

	static FObject EmitterSummary(UNiagaraSystem& System, int32 Index, FJsonObject& CVars, bool bReady)
	{
		const FNiagaraEmitterHandle& Handle = System.GetEmitterHandles()[Index];
		FObject Emitter = MakeShared<FJsonObject>();
		Emitter->SetStringField(TEXT("emitterName"), Handle.GetName().ToString());
		Emitter->SetStringField(TEXT("emitterHandleId"), FormatId(Handle.GetId()));
		Emitter->SetStringField(TEXT("emitterMode"), UVisualEffectAutoFlowToolset::EnumToString(Handle.GetEmitterMode()));
		Emitter->SetBoolField(TEXT("enabled"), Handle.GetIsEnabled());
		const bool bAllowed = System.IsAllowedByScalability() && Handle.GetIsEnabled() && Handle.IsAllowedByScalability();
		Emitter->SetBoolField(TEXT("allowedOnCurrentPlatform"), bAllowed);
		if (const FNiagaraPlatformSet* Platforms = Handle.GetPlatformSet())
		{
			RecordCVars(*Platforms, CVars);
		}

		// This exported visitor also works for stateless emitters without pulling private Niagara headers into the plugin.
		FValueList Renderers;
		Handle.ForEachEnabledRendererWithIndex([&](const UNiagaraRendererProperties* Renderer, int32 RendererIndex)
		{
			RecordCVars(Renderer->Platforms, CVars);
			FObject Entry = MakeShared<FJsonObject>();
			Entry->SetNumberField(TEXT("index"), RendererIndex);
			Entry->SetStringField(TEXT("className"), Renderer->GetClass()->GetName());
			Entry->SetBoolField(TEXT("allowedOnCurrentPlatform"), bAllowed && Renderer->GetIsActive());
			if (Handle.GetEmitterMode() == ENiagaraEmitterMode::Stateless)
			{
				TArray<UMaterialInterface*> Materials;
				Renderer->GetUsedMaterials(nullptr, Materials);
				FValueList Paths;
				for (const UMaterialInterface* Material : Materials)
				{
					Paths.Add(MakeShared<FJsonValueString>(GetPathNameSafe(Material)));
				}
				Entry->SetArrayField(TEXT("materials"), MoveTemp(Paths));
			}
			Renderers.Add(MakeShared<FJsonValueObject>(Entry));
		});
		Emitter->SetArrayField(TEXT("enabledRenderers"), MoveTemp(Renderers));

		if (Handle.GetEmitterMode() == ENiagaraEmitterMode::Stateless)
		{
			Emitter->SetStringField(TEXT("coverage"), Handle.GetStatelessEmitter() ? TEXT("StatelessRendererOnly") : TEXT("MissingEmitter"));
			return Emitter;
		}

		const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
		if (!Data)
		{
			Emitter->SetStringField(TEXT("coverage"), TEXT("MissingEmitterData"));
			return Emitter;
		}
		Emitter->SetStringField(TEXT("coverage"), TEXT("Standard"));
		Emitter->SetStringField(TEXT("emitterVersion"), FormatId(Data->Version.VersionGuid));
		const FVersionedNiagaraEmitter Parent = Data->GetParent();
		if (Parent.Emitter)
		{
			Emitter->SetStringField(TEXT("parentPath"), Parent.Emitter->GetPathName());
			Emitter->SetStringField(TEXT("parentVersion"), FormatId(Parent.Version));
		}
		for (const FNiagaraEmitterScalabilityOverride& Override : Data->ScalabilityOverrides.Overrides)
		{
			RecordCVars(Override.Platforms, CVars);
		}
		const FNiagaraEmitterScalabilitySettings& Resolved = Data->GetScalabilitySettings();
		Emitter->SetNumberField(TEXT("activeSpawnCountScale"), Resolved.bScaleSpawnCount ? Resolved.SpawnCountScale : 1.0f);
		Emitter->SetObjectField(TEXT("profile"), Describe(UVisualEffectAutoFlowToolset_Topology::BuildEmitterProfile(System, Index)));
		Emitter->SetObjectField(TEXT("graph"), GraphSummary(Data->GraphSource.Get()));
		Emitter->SetArrayField(TEXT("simulationStages"), StageSummary(*Data));
		FValueList Events;
		for (const FVisualEffectAutoFlowEventHandlerInfo& Info : UVisualEffectAutoFlowToolset_Topology::GetEventHandlers(&System, Handle.GetName()))
		{
			FObject Item = Describe(Info);
			const FNiagaraEventScriptProperties& Handler = Data->GetEventHandlers()[Info.Index];
			if (Handler.Script)
			{
				Item->SetStringField(TEXT("usageId"), FormatId(Handler.Script->GetUsageId()));
			}
			Item->SetStringField(TEXT("sourceEmitterId"), FormatId(Handler.SourceEmitterID.IsValid() ? Handler.SourceEmitterID : Handle.GetId()));
			Events.Add(MakeShared<FJsonValueObject>(Item));
		}
		Emitter->SetArrayField(TEXT("eventHandlers"), MoveTemp(Events));

		const FVisualEffectAutoFlowAttributeSet Layout = UVisualEffectAutoFlowToolset_Attributes::BuildAttributeSet(System, Index);
		FObject Attributes = Describe(Layout);
		if (!Layout.bCompiledDataValid)
		{
			Attributes->SetField(TEXT("bytesPerParticle"), MakeShared<FJsonValueNull>());
		}
		if (!Layout.bCompiledDataValid || Data->AllocationMode == EParticleAllocationMode::AutomaticEstimate)
		{
			Attributes->SetField(TEXT("estimatedBytesAtPreAllocation"), MakeShared<FJsonValueNull>());
		}
		if (Data->AllocationMode == EParticleAllocationMode::AutomaticEstimate)
		{
			Attributes->SetField(TEXT("preAllocationCount"), MakeShared<FJsonValueNull>());
		}
		Attributes->SetBoolField(TEXT("verifiedForCurrentTarget"), Layout.bCompiledDataValid && bReady && bAllowed);
		Emitter->SetObjectField(TEXT("attributes"), Attributes);
		Emitter->SetObjectField(TEXT("attributeFlow"), Describe(UVisualEffectAutoFlowToolset_Attributes::BuildAttributeFlow(System, Index)));
		return Emitter;
	}

	static FObject AuditSummary(UNiagaraSystem& System)
	{
		FVisualEffectAutoFlowAuditReport Report = UVisualEffectAutoFlowToolset_Audit::RunAudit(System, EVisualEffectAutoFlowSeverity::Info);
		// Keep ties stable even if a rule uses a map to collect findings.
		Report.Findings.StableSort([](const FVisualEffectAutoFlowAuditFinding& A, const FVisualEffectAutoFlowAuditFinding& B)
		{
			if (A.Severity != B.Severity) { return A.Severity > B.Severity; }
			if (A.RuleId != B.RuleId) { return A.RuleId < B.RuleId; }
			if (A.EmitterName != B.EmitterName) { return A.EmitterName < B.EmitterName; }
			return A.Message < B.Message;
		});
		FObject Audit = Describe(Report);
		Audit->SetStringField(TEXT("evidence"), TEXT("Static"));
		Audit->SetNumberField(TEXT("ruleSetVersion"), 1);
		const UVisualEffectAutoFlowSettings* Settings = GetDefault<UVisualEffectAutoFlowSettings>();
		FObject Thresholds = MakeShared<FJsonObject>();
		Thresholds->SetNumberField(TEXT("cpuParticleCountThreshold"), Settings->CpuParticleCountThreshold);
		Thresholds->SetNumberField(TEXT("maxBytesPerParticle"), Settings->MaxBytesPerParticle);
		Thresholds->SetNumberField(TEXT("maxWarmupSeconds"), Settings->MaxWarmupSeconds);
		Thresholds->SetNumberField(TEXT("lowQualityMaxSpawnCountScale"), Settings->LowQualityMaxSpawnCountScale);
		Thresholds->SetNumberField(TEXT("maxSimStageIterations"), Settings->MaxSimStageIterations);
		Audit->SetObjectField(TEXT("thresholds"), Thresholds);
		return Audit;
	}
}

TSharedRef<FJsonObject> UVisualEffectAutoFlowToolset_Snapshot::BuildSnapshot(UNiagaraSystem& System)
{
	using namespace UE::VisualEffectAutoFlow::Snapshot;
	check(IsInGameThread());
	FObject Snapshot = MakeShared<FJsonObject>();
	Snapshot->SetNumberField(TEXT("schemaVersion"), 1);
	Snapshot->SetStringField(TEXT("systemPath"), System.GetPathName());
	Snapshot->SetStringField(TEXT("baseRevision"), FVisualEffectAutoFlowPatch::GetBaseRevision(&System));
	Snapshot->SetStringField(TEXT("engineVersion"), FEngineVersion::Current().ToString());
	Snapshot->SetBoolField(TEXT("packageDirty"), System.GetPackage()->IsDirty());
	Snapshot->SetStringField(TEXT("effectTypePath"), System.GetEffectType() ? System.GetEffectType()->GetPathName() : FString());

	FObject SystemData = MakeShared<FJsonObject>();
	SystemData->SetNumberField(TEXT("warmupSeconds"), System.GetWarmupTime());
	SystemData->SetNumberField(TEXT("maxPoolSize"), System.MaxPoolSize);
	SystemData->SetNumberField(TEXT("poolPrimeSize"), System.PoolPrimeSize);
	SystemData->SetBoolField(TEXT("requireCurrentFrameData"), System.bRequireCurrentFrameData);
	SystemData->SetBoolField(TEXT("fixedBounds"), System.bFixedBounds);
	SystemData->SetBoolField(TEXT("trimAttributes"), System.ShouldTrimAttributes());
	const UNiagaraScript* Spawn = System.GetSystemSpawnScript();
	SystemData->SetObjectField(TEXT("graph"), GraphSummary(Spawn ? Spawn->GetLatestSource() : nullptr));
	Snapshot->SetObjectField(TEXT("system"), SystemData);
	Snapshot->SetArrayField(TEXT("userParameters"), UserParameters(System.GetExposedParameters()));

	const FVisualEffectAutoFlowCompileResult Compilation = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(System);
	Snapshot->SetObjectField(TEXT("compilation"), Describe(Compilation));
	FObject CVars = MakeShared<FJsonObject>();
	Snapshot->SetObjectField(TEXT("activeScalability"), ActiveScalability(System, CVars));
	FValueList QualityMasks;
	for (int32 Level = 0; Level < GetNumQualityLevels(); ++Level)
	{
		FObject Preview = Describe(UVisualEffectAutoFlowToolset_Scalability::ResolveEffectiveScalability(System, Level));
		Preview->RemoveField(TEXT("limitations"));
		QualityMasks.Add(MakeShared<FJsonValueObject>(Preview));
	}
	Snapshot->SetArrayField(TEXT("qualityMaskPreview"), MoveTemp(QualityMasks));

	FValueList Emitters;
	for (int32 Index = 0; Index < System.GetEmitterHandles().Num(); ++Index)
	{
		Emitters.Add(MakeShared<FJsonValueObject>(EmitterSummary(System, Index, *CVars, Compilation.bReady)));
	}
	Snapshot->SetArrayField(TEXT("emitters"), MoveTemp(Emitters));
	Snapshot->SetObjectField(TEXT("audit"), AuditSummary(System));

	FValueList Limits;
	Limits.Add(MakeShared<FJsonValueString>(TEXT("Static observations only. No runtime overrides, timings, actual allocation sizes or proof an attribute is unused.")));
	Limits.Add(MakeShared<FJsonValueString>(TEXT("Quality masks ignore profiles, CVar conditions and runtime clamps. Active settings use engine-resolved gates. Profile names describe the host and preview, not private Niagara overrides.")));
	Limits.Add(MakeShared<FJsonValueString>(TEXT("Graph calls include authored branches. Missing defaults, source and zero transient op counts cannot establish zero cost.")));
	if (!Compilation.bReady)
	{
		Limits.Add(MakeShared<FJsonValueString>(TEXT("Compilation is not ready. Cached stages, layouts and compiled-data findings may be stale.")));
	}
	Snapshot->SetArrayField(TEXT("limitations"), MoveTemp(Limits));
	return Snapshot;
}

FString UVisualEffectAutoFlowToolset_Snapshot::GetSystemSnapshot(UNiagaraSystem* System)
{
	if (!ValidateSystem(System))
	{
		return {};
	}
	FString Json;
	if (!FJsonSerializer::Serialize(BuildSnapshot(*System), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json)))
	{
		Error(TEXT("Unable to serialize Niagara snapshot."));
		return {};
	}
	return Json;
}
