#include "VisualEffectAutoFlowHlsl.h"

#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "VisualEffectAutoFlowMaterialEdit.h"
#include "VisualEffectAutoFlowPlan.h"
#include "VisualEffectAutoFlowGraph.h"
#include "UObject/StrongObjectPtr.h"
#include "Materials/Material.h"
#include "NiagaraSpriteRendererProperties.h"
#include "VisualEffectAutoFlowHlslAnalysis.h"
#include "VisualEffectAutoFlowStatic.h"
#include "VisualEffectAutoFlowPatch.h"
#include "VisualEffectAutoFlowSettings.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#if __has_include("NiagaraScriptAuthoringUtilities.h")
#include "NiagaraScriptAuthoringUtilities.h"
#endif
#include "NiagaraScriptSource.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace VisualEffectAutoFlowHlsl
{
	static thread_local const FPreviewScope* PreviewScope = nullptr;

	FPreviewScope::FPreviewScope(const FString& InSystem, const TArray<FString>& InModules, const TArray<FString>& InMaterials, bool bInGraph)
		: System(InSystem), Modules(InModules), Materials(InMaterials), bGraph(bInGraph), Previous(PreviewScope)
	{
		check(IsInGameThread());
		PreviewScope = this;
	}

	FPreviewScope::~FPreviewScope() { PreviewScope = Previous; }

	bool CanEditGraph(const FString& Path, UNiagaraSystem& Target)
	{
		return GetDefault<UVisualEffectAutoFlowSettings>()->EditableGraphSystems.Contains(Path)
			|| (PreviewScope && PreviewScope->bGraph && Path == PreviewScope->System
				&& Target.GetOuter() == GetTransientPackage() && Target.HasAnyFlags(RF_Transient));
	}

	struct FTarget
	{
		UNiagaraNodeFunctionCall* Call = nullptr;
		UNiagaraScript* Module = nullptr;
		UNiagaraGraph* Graph = nullptr;
		UNiagaraNodeCustomHlsl* Node = nullptr;
		FString Id, Body, ModuleRevision, Emitter, EmitterId, Usage, UsageId, Stage;
		bool bFluid = false;
		bool bCustom = false;
		bool bAllowed = false;
		bool bProjectAllowed = false;
	};

	static FString Guid(const FGuid& Id) { return Id.ToString(EGuidFormats::DigitsWithHyphens); }

	static bool Fail(FString& Error, const FString& Message)
	{
		Error = Message;
		return false;
	}

	static UNiagaraGraph* GraphOf(UNiagaraScript* Script)
	{
		auto* Source = Cast<UNiagaraScriptSource>(Script->GetLatestSource());
		return Source && Source->NodeGraph && Source->NodeGraph->IsIn(Script) ? Source->NodeGraph.Get() : nullptr;
	}

	static bool IsManaged(UNiagaraGraph& Graph)
	{
		auto& Meta = Graph.GetPackage()->GetMetaData();
		return Meta.HasValue(&Graph, TEXT("NiagaraModuleAuthoring.Definition.v1"))
			|| Meta.HasValue(&Graph, TEXT("NiagaraModuleAuthoring.Fingerprint.v1"));
	}

	static UNiagaraNodeCustomHlsl* SingleNode(UNiagaraGraph* Graph)
	{
		TArray<UNiagaraNodeCustomHlsl*> Nodes;
		Graph->GetNodesOfClass(Nodes);
		return Nodes.Num() == 1 && Nodes[0]->IsNodeEnabled() ? Nodes[0] : nullptr;
	}

	static bool ReadBody(UNiagaraScript* Script, UNiagaraGraph* Graph, bool bFluid, FString& Body)
	{
		const auto* Node = SingleNode(Graph);
		if (!Node) { return false; }
		if (bFluid || !IsManaged(*Graph))
		{
			Body = VisualEffectAutoFlowStatic::Body(*Node);
		}
		else
		{
#if __has_include("NiagaraScriptAuthoringUtilities.h")
			FNiagaraModuleAuthoringDefinition Def;
			FString Why;
			if (!FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Def, Why)) { return false; }
			Body = MoveTemp(Def.Hlsl);
#else
			return false;
#endif
		}
		return !Body.IsEmpty();
	}

	static TArray<FTarget> Collect(UNiagaraSystem& System, const FString& SourcePath, const FString& Revision)
	{
		const auto* Settings = GetDefault<UVisualEffectAutoFlowSettings>();
		const bool bApproved = !Revision.IsEmpty() && Settings->EditableHlslSystems.Contains(SourcePath);
		TArray<FTarget> Found;
		TMap<UNiagaraScript*, FString> ModuleRevisions;
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			const auto* Data = Handle.GetEmitterData();
			const auto* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource.Get()) : nullptr;
			if (!Handle.GetIsEnabled() || !Source || !Source->NodeGraph || !Source->NodeGraph->IsIn(&System)) { continue; }
			TArray<UNiagaraNodeOutput*> Outputs;
			Source->NodeGraph->GetNodesOfClass(Outputs);
			for (const UNiagaraNodeOutput* Output : Outputs)
			{
				FString StageName;
				if (Output->GetUsage() == ENiagaraScriptUsage::ParticleSimulationStageScript)
				{
					for (const auto* Stage : Data->GetSimulationStages())
					{
						if (Stage && Stage->bEnabled && Stage->Script && Stage->Script->GetUsageId() == Output->GetUsageId())
						{
							StageName = Stage->SimulationStageName.ToString();
							break;
						}
					}
					if (StageName.IsEmpty()) { continue; }
				}
				TArray<UNiagaraNode*> Nodes;
				Source->NodeGraph->BuildTraversal(Nodes, Output->GetUsage(), Output->GetUsageId());
				for (auto* Node : Nodes)
				{
					auto* Call = Cast<UNiagaraNodeFunctionCall>(Node);
					auto* Script = Call ? Call->FunctionScript.Get() : nullptr;
					if (!Script || !Call->IsNodeEnabled() || !Call->NodeGuid.IsValid() || !Call->IsIn(&System)
						|| !Script->IsAsset() || Script->GetUsage() != ENiagaraScriptUsage::Module || Script->IsVersioningEnabled()
						|| !Script->GetPathName().StartsWith(TEXT("/Game/")) || Script->GetPackage()->IsDirty()) { continue; }
					FTarget Target;
					Target.Graph = GraphOf(Script);
					if (!Target.Graph) { continue; }
					Target.bFluid = FString(Script->GetPackage()->GetMetaData().GetValue(Script, TEXT("AutoflowFluidModule"))) == TEXT("1");
					if (!ReadBody(Script, Target.Graph, Target.bFluid, Target.Body)) { continue; }
					Target.Node = SingleNode(Target.Graph);
					Target.bCustom = !Target.bFluid && !IsManaged(*Target.Graph);
					if (!ModuleRevisions.Contains(Script))
					{
						FString File;
						if (!FPackageName::DoesPackageExist(Script->GetPackage()->GetName(), &File)) { continue; }
						const auto Hash = FMD5Hash::HashFile(*File);
						if (!Hash.IsValid()) { continue; }
						ModuleRevisions.Add(Script, LexToString(Hash));
					}
					Target.Call = Call;
					Target.Module = Script;
					Target.ModuleRevision = ModuleRevisions.FindChecked(Script);
					Target.Emitter = Handle.GetName().ToString();
					Target.EmitterId = Guid(Handle.GetId());
					Target.Usage = StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(static_cast<int64>(Output->GetUsage()));
					Target.UsageId = Guid(Output->GetUsageId());
					Target.Stage = StageName;
					Target.bProjectAllowed = bApproved && Settings->EditableHlslModules.Contains(Script->GetPathName());
					Target.bAllowed = Target.bProjectAllowed || (PreviewScope && PreviewScope->System == SourcePath
						&& PreviewScope->Modules.Contains(Script->GetPathName()));
					const FString Key = FString::Join(TArray<FString>{ SourcePath, Revision, Target.EmitterId, Guid(Handle.GetInstance().Version),
						Target.Usage, Target.UsageId, Guid(Call->NodeGuid), Script->GetPathName(), Target.ModuleRevision, Target.Body }, TEXT("|"));
					Target.Id = FGuid::NewDeterministicGuid(Key).ToString();
					Found.Add(MoveTemp(Target));
				}
			}
		}
		return Found;
	}

	static bool Baseline(UNiagaraSystem* System, FString& Revision, FString& Error)
	{
		if (!IsInGameThread() || !IsValid(System) || System->HasActiveCompilations() || System->HasOutstandingCompilationRequests(true))
		{
			return Fail(Error, TEXT("Expected a System with no pending compilation."));
		}
		Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(System);
		return !Revision.IsEmpty() || Fail(Error, TEXT("HLSL targeting requires a clean saved System."));
	}

	static TSharedRef<FJsonObject> Expect(const FTarget& Target, bool bWithBody)
	{
		const auto Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("modulePath"), Target.Module->GetPathName());
		Json->SetStringField(TEXT("moduleRevision"), Target.ModuleRevision);
		Json->SetStringField(TEXT("nodeGuid"), Guid(Target.Call->NodeGuid));
		Json->SetStringField(TEXT("emitterHandleId"), Target.EmitterId);
		Json->SetStringField(TEXT("usageId"), Target.UsageId);
		if (bWithBody) { Json->SetStringField(TEXT("hlsl"), Target.Body); }
		return Json;
	}

	bool IsParticleCall(UNiagaraSystem& System, const FString& TargetId)
	{
		const FString Revision = FVisualEffectAutoFlowPatch::GetBaseRevision(&System);
		for (const auto& Target : Collect(System, System.GetPathName(), Revision))
		{
			if (Target.Id == TargetId)
			{
				return Target.Usage == TEXT("ParticleSpawnScript") || Target.Usage == TEXT("ParticleSpawnScriptInterpolated")
					|| Target.Usage == TEXT("ParticleUpdateScript");
			}
		}
		return false;
	}

	bool Describe(UNiagaraSystem* System, const FString& TargetId, FString& OutJson, FString& Error, bool bAllDetails)
	{
		FString Revision;
		if (!Baseline(System, Revision, Error)) { return false; }
		auto Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("asset"), System->GetPathName());
		Root->SetStringField(TEXT("baseRevision"), Revision);
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const FTarget& Target : Collect(*System, System->GetPathName(), Revision))
		{
			if (!TargetId.IsEmpty() && Target.Id != TargetId) { continue; }
			const auto Row = Expect(Target, bAllDetails || !TargetId.IsEmpty());
			Row->SetBoolField(TEXT("projectAllowed"), Target.bProjectAllowed);
			Row->SetStringField(TEXT("targetId"), Target.Id);
			Row->SetStringField(TEXT("emitter"), Target.Emitter);
			Row->SetStringField(TEXT("usage"), Target.Usage);
			Row->SetStringField(TEXT("stageName"), Target.Stage);
			Row->SetBoolField(TEXT("allowed"), Target.bAllowed);
			Row->SetStringField(TEXT("kind"), Target.bFluid ? TEXT("FluidDI") : Target.bCustom ? TEXT("CustomModule") : TEXT("ManagedModule"));
			Row->SetStringField(TEXT("customNodeGuid"), Guid(Target.Node->NodeGuid));
			Row->SetBoolField(TEXT("algorithmOnly"), Target.bCustom);
			if (bAllDetails || !TargetId.IsEmpty())
			{
				TArray<TSharedPtr<FJsonValue>> Pins;
				auto AddPin = [&Pins](const FNiagaraVariableBase& Pin, const TCHAR* Direction)
				{
					auto Info = MakeShared<FJsonObject>();
					Info->SetStringField(TEXT("name"), Pin.GetName().ToString());
					Info->SetStringField(TEXT("type"), Pin.GetType().GetName());
					Info->SetStringField(TEXT("direction"), Direction);
					Pins.Add(MakeShared<FJsonValueObject>(Info));
				};
				for (const auto& Input : Target.Node->Signature.Inputs) { AddPin(Input, TEXT("input")); }
				for (const auto& Output : Target.Node->Signature.Outputs) { AddPin(Output, TEXT("output")); }
				Row->SetArrayField(TEXT("pins"), MoveTemp(Pins));
				Row->SetObjectField(TEXT("analysis"), VisualEffectAutoFlowHlslAnalysis::Analyze(Target.Body));
				Row->SetStringField(TEXT("proposal"), TEXT("ProposeHlslAlgorithm takes a complete body, rationale and artist check. Preserve pin and write contracts. Bounded int/uint for loops, control flow and existing DI reads may change."));
			}
			FString Replacement, Why;
			if (!Target.bCustom && VisualEffectAutoFlowHlslRules::Suggest(Target.Body, Replacement, Why))
			{
				Row->SetStringField(TEXT("suggestion"), Why);
				if (!TargetId.IsEmpty()) { Row->SetStringField(TEXT("suggestedHlsl"), Replacement); }
			}
			Items.Add(MakeShared<FJsonValueObject>(Row));
		}
		if (!TargetId.IsEmpty() && Items.Num() != 1) { return Fail(Error, TEXT("HLSL target missing, stale or ambiguous. Refresh targets.")); }
		Root->SetArrayField(TEXT("targets"), Items);
		return FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&OutJson));
	}

	static bool Resolve(UNiagaraSystem& System, const FString& SourcePath, const FString& Revision, const FString& TargetId, FTarget& Out, FString& Error)
	{
		int32 Matches = 0;
		for (const FTarget& Candidate : Collect(System, SourcePath, Revision))
		{
			if (Candidate.Id == TargetId) { Out = Candidate; ++Matches; }
		}
		if (Matches != 1) { return Fail(Error, TEXT("HLSL target missing, stale or ambiguous. Refresh targets.")); }
		return Out.bAllowed || Fail(Error, TEXT("HLSL policy requires both EditableHlslSystems and EditableHlslModules."));
	}

	static bool ValidateBody(const FTarget& Target, const FString& Body, const FString* AlgorithmCheck, FString& Error)
	{
		if (AlgorithmCheck)
		{
			if (AlgorithmCheck->TrimStartAndEnd().IsEmpty() || AlgorithmCheck->Len() > 1024)
			{
				return Fail(Error, TEXT("Specify visual risks and an artist acceptance check (1-1024 characters)."));
			}
			return VisualEffectAutoFlowHlslRules::ValidateAlgorithm(Target.Body, Body, Error);
		}
		if (Target.bCustom) { return Fail(Error, TEXT("Use ProposeHlslAlgorithm for a hand-authored module.")); }
		return VisualEffectAutoFlowHlslRules::Validate(Target.Body, Body, Error);
	}

	// The renderer belongs to this emitter instance. Never edit a parent emitter or a user material binding.
	static UNiagaraSpriteRendererProperties* Sprite(UNiagaraSystem& System, const FString& Emitter, const FString& Path)
	{
		UNiagaraSpriteRendererProperties* Found = nullptr;
		for (const auto& Handle : System.GetEmitterHandles())
		{
			if (Guid(Handle.GetId()) != Emitter || !Handle.GetIsEnabled() || !Handle.GetEmitterData()) { continue; }
			for (auto* Renderer : Handle.GetEmitterData()->GetRenderers())
			{
				auto* Slot = Cast<UNiagaraSpriteRendererProperties>(Renderer);
				if (!Slot || !Renderer->GetIsEnabled() || !Slot->Material || !Slot->IsIn(&System)) { continue; }
				if (Path.IsEmpty() ? Slot->Material->GetOuter() != &System : Slot->Material->GetPathName() != Path) { continue; }
				if (Found || Slot->MICMaterial || Renderer->NeedsMIDsForMaterials()
					|| !Slot->MaterialUserParamBinding.Parameter.GetName().IsNone()) { return nullptr; }
				Found = Slot;
			}
		}
		return Found;
	}

	static bool MaterialRevision(UNiagaraSystem& System, const FString& Emitter, const FString& Path, FString& Revision, FString& Error)
	{
		auto* Slot = Sprite(System, Emitter, Path);
		FString File;
		if (!Slot || !Slot->Material->IsAsset() || Slot->Material->GetPackage()->IsDirty()
			|| !FPackageName::DoesPackageExist(Slot->Material->GetPackage()->GetName(), &File))
		{
			return Fail(Error, TEXT("Expected one unambiguous saved sprite material in the target emitter, without dynamic overrides."));
		}
		const auto Hash = FMD5Hash::HashFile(*File);
		if (!Hash.IsValid()) { return Fail(Error, TEXT("Cannot read material revision.")); }
		Revision = LexToString(Hash);
		return true;
	}

	bool MakeProposal(UNiagaraSystem& System, VisualEffectAutoFlowPlan::FProposal& Proposal, FString& OutJson)
	{
		FString& Error = Proposal.Error;
		if (Proposal.Graph.IsEmpty())
		{
			return MakePatch(&System, Proposal.TargetId, Proposal.Hlsl, Proposal.Reason, OutJson, Error,
				&Proposal.Check, Proposal.MaterialPath.IsEmpty() ? nullptr : &Proposal);
		}
		if (!PreviewScope || !PreviewScope->bGraph || PreviewScope->System != System.GetPathName())
		{
			return Fail(Error, TEXT("Graph proposals require --preview-graph."));
		}

		TSharedPtr<FJsonObject> Root;
		if (Proposal.IsGraphOnly())
		{
			FString Revision;
			if (!Baseline(&System, Revision, Error)) { return false; }
			Root = MakeShared<FJsonObject>();
			Root->SetStringField(TEXT("asset"), System.GetPathName());
			Root->SetNumberField(TEXT("schema"), 1);
			Root->SetStringField(TEXT("baseRevision"), Revision);
			auto Step = MakeShared<FJsonObject>();
			Step->SetStringField(TEXT("id"), TEXT("local-graph"));
			Step->SetStringField(TEXT("op"), TEXT("OptimizeGraph"));
			Step->SetStringField(TEXT("targetId"), Proposal.TargetId);
			Step->SetStringField(TEXT("reason"), Proposal.Reason);
			Step->SetStringField(TEXT("check"), Proposal.Check);
			Step->SetObjectField(TEXT("expect"), MakeShared<FJsonObject>());
			Root->SetArrayField(TEXT("operations"), {MakeShared<FJsonValueObject>(Step)});
			if (!Proposal.MaterialPath.IsEmpty())
			{
				FGuid Emitter;
				FString FirstEmitter;
				for (const auto& Action : Proposal.Graph)
				{
					if (Action->AsObject()->TryGetStringField(TEXT("emitterId"), FirstEmitter)) { break; }
				}
				if (!PreviewScope->Materials.Contains(Proposal.MaterialPath)
					|| !FGuid::ParseExact(FirstEmitter, EGuidFormats::Digits, Emitter))
				{
					return Fail(Error, TEXT("Graph material experiments require --preview-material on the first emitter."));
				}
				Proposal.ProbeEmitter = Guid(Emitter);
				if (!MaterialRevision(System, Proposal.ProbeEmitter, Proposal.MaterialPath, Proposal.MaterialRevision, Error)) { return false; }
			}
		}
		else
		{
			FString BodyPatch;
			if (!MakePatch(&System, Proposal.TargetId, Proposal.Hlsl, Proposal.Reason, BodyPatch, Error, &Proposal.Check, &Proposal)
				|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(BodyPatch), Root) || !Root) { return false; }
		}
		Proposal.bControl = false;
		const auto& Operation = Root->GetArrayField(TEXT("operations"))[0]->AsObject();
		Operation->SetArrayField(TEXT("niagaraGraph"), Proposal.Graph);
		Operation->GetObjectField(TEXT("expect"))->SetStringField(TEXT("materialBindings"), VisualEffectAutoFlowGraph::MaterialBindings(System));
		return FJsonSerializer::Serialize(Root.ToSharedRef(), TJsonWriterFactory<>::Create(&OutJson));
	}

	bool CheckOriginal(UNiagaraSystem& Final, const VisualEffectAutoFlowPlan::FProposal& Probe, FString& Error)
	{
		FString Current;
		return MaterialRevision(Final, Probe.ProbeEmitter, Probe.MaterialPath, Current, Error)
			&& (Current == Probe.MaterialRevision || Fail(Error, TEXT("Source material changed during evaluation.")));
	}

	UNiagaraSystem* MakeProbe(UNiagaraSystem& Final, const VisualEffectAutoFlowPlan::FProposal& Probe, FString& Error)
	{
		if (!CheckOriginal(Final, Probe, Error)) { return nullptr; }
		UObject* Outer = GetTransientPackage();
		const FName Name = MakeUniqueObjectName(Outer, Final.GetClass(), TEXT("AF_MaterialProbe"));
		TStrongObjectPtr<UNiagaraSystem> Copy(Cast<UNiagaraSystem>(StaticDuplicateObject(&Final, Outer, Name,
			RF_AllFlags & ~(RF_Public | RF_Standalone | RF_Transactional))));
		if (!Copy.IsValid()) { Error = TEXT("Cannot isolate material experiment."); return nullptr; }
		Copy->SetFlags(RF_Transient);
		auto* Slot = Sprite(*Copy, Probe.ProbeEmitter, Probe.MaterialPath);
		if (!Slot || Slot == Sprite(Final, Probe.ProbeEmitter, Probe.MaterialPath))
		{
			Error = TEXT("Material experiment requires a private sprite renderer.");
			return nullptr;
		}
		UMaterial* Local = Probe.MaterialGraph
			? VisualEffectAutoFlowMaterialEdit::BuildGraph(*Slot->Material, *Probe.MaterialGraph, Error, Outer)
			: VisualEffectAutoFlowMaterialEdit::Build(*Slot->Material, Probe.MaterialHlsl, false, Error, Outer);
		if (!Local || Local->GetOuter() != Outer || !Local->HasAnyFlags(RF_Transient))
		{
			if (Error.IsEmpty()) { Error = TEXT("Could not build a transient material."); }
			return nullptr;
		}
		Slot->Material = Local;
		return Copy.Get();
	}

	bool MakePatch(UNiagaraSystem* System, const FString& TargetId, const FString& Optimized, const FString& Reason, FString& OutJson, FString& Error,
		const FString* AlgorithmCheck, VisualEffectAutoFlowPlan::FProposal* Probe)
	{
		FTarget Target;
		FString Revision;
		if (!Baseline(System, Revision, Error) || !Resolve(*System, System->GetPathName(), Revision, TargetId, Target, Error)) { return false; }
		FString Body = Optimized, Why = Reason.TrimStartAndEnd();
		if (Body.IsEmpty() && (AlgorithmCheck || Target.bCustom || !VisualEffectAutoFlowHlslRules::Suggest(Target.Body, Body, Why)))
		{
			return Fail(Error, TEXT("No automatic rewrite. Read the selected target and provide a complete proposed body and reason."));
		}
		if (Why.IsEmpty() || Why.Len() > 1024) { return Fail(Error, TEXT("Provide an optimization reason (1-1024 characters).")); }
		if (Probe && !Probe->MaterialPath.IsEmpty())
		{
			if (!AlgorithmCheck || !PreviewScope || PreviewScope->System != System->GetPathName()
				|| !PreviewScope->Materials.Contains(Probe->MaterialPath))
			{
				return Fail(Error, TEXT("A material experiment requires an explicit --preview-material grant."));
			}
			Probe->ProbeEmitter = Target.EmitterId;
			Probe->bControl = Body.Equals(Target.Body, ESearchCase::CaseSensitive);
			if (!MaterialRevision(*System, Target.EmitterId, Probe->MaterialPath, Probe->MaterialRevision, Error)) { return false; }
		}
		if (Probe && !Probe->Graph.IsEmpty()) { Probe->bControl = Body.Equals(Target.Body, ESearchCase::CaseSensitive); }
		if ((!Probe || !Probe->bControl) && !ValidateBody(Target, Body, AlgorithmCheck, Error)) { return false; }
		auto Patch = MakeShared<FJsonObject>();
		Patch->SetNumberField(TEXT("schema"), 1);
		Patch->SetStringField(TEXT("asset"), System->GetPathName());
		Patch->SetStringField(TEXT("baseRevision"), Revision);
		auto Op = MakeShared<FJsonObject>();
		Op->SetStringField(TEXT("id"), TEXT("local-hlsl"));
		Op->SetStringField(TEXT("op"), TEXT("OptimizeHlsl"));
		Op->SetStringField(TEXT("targetId"), Target.Id);
		Op->SetObjectField(TEXT("expect"), Expect(Target, true));
		Op->SetStringField(TEXT("reason"), Why);
		if (AlgorithmCheck)
		{
			Op->SetStringField(TEXT("mode"), TEXT("Algorithm"));
			Op->SetStringField(TEXT("check"), AlgorithmCheck->TrimStartAndEnd());
		}
		// A material recipe never enters a patch, transaction or saved candidate.
		Op->SetStringField(TEXT("value"), Body);
		Patch->SetArrayField(TEXT("operations"), {MakeShared<FJsonValueObject>(Op)});
		return FJsonSerializer::Serialize(Patch, TJsonWriterFactory<>::Create(&OutJson));
	}

	bool VerifyLocalCopy(UNiagaraSystem& System, const FJsonObject& Operation)
	{
		const auto& Expected = Operation.GetObjectField(TEXT("expect"));
		if (Operation.HasField(TEXT("material"))) { return false; }
		const bool bUnchanged = Operation.GetStringField(TEXT("value")).Equals(Expected->GetStringField(TEXT("hlsl")), ESearchCase::CaseSensitive);
		int32 Matches = 0;
		for (const auto& Handle : System.GetEmitterHandles())
		{
			if (Guid(Handle.GetId()) != Expected->GetStringField(TEXT("emitterHandleId"))) { continue; }
			const auto* Data = Handle.GetEmitterData();
			const auto* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource.Get()) : nullptr;
			if (!Source || !Source->NodeGraph || !Source->NodeGraph->IsIn(&System)) { return false; }
			for (UEdGraphNode* Node : Source->NodeGraph->Nodes)
			{
				auto* Call = Cast<UNiagaraNodeFunctionCall>(Node);
				if (!Call || Guid(Call->NodeGuid) != Expected->GetStringField(TEXT("nodeGuid"))) { continue; }
				auto* Copy = Call->FunctionScript.Get();
				auto* Graph = Copy ? GraphOf(Copy) : nullptr;
				if (!Graph || (bUnchanged ? Copy->GetPathName() != Expected->GetStringField(TEXT("modulePath"))
					: !Copy->IsIn(&System) || !System.ScratchPadScripts.Contains(Copy))) { return false; }
				FString Body;
				const bool bFluid = FString(Copy->GetPackage()->GetMetaData().GetValue(Copy, TEXT("AutoflowFluidModule"))) == TEXT("1");
				if (!ReadBody(Copy, Graph, bFluid, Body) || !Body.Equals(Operation.GetStringField(TEXT("value")), ESearchCase::CaseSensitive)) { return false; }
				++Matches;
			}
		}
		return Matches == 1;
	}

	bool ApplyLocalCopy(UNiagaraSystem& System, const FString& SourcePath, const FString& BaseRevision, const FJsonObject& Operation, FString& Error)
	{
		FTarget Target;
		if (!Resolve(System, SourcePath, BaseRevision, Operation.GetStringField(TEXT("targetId")), Target, Error)) { return false; }
		if (!Target.bProjectAllowed && (System.GetOuter() != GetTransientPackage() || !System.HasAnyFlags(RF_Transient)))
		{
			return Fail(Error, TEXT("Session permission is limited to transient candidates. Applying a patch requires project permission."));
		}
		const auto& Expected = Operation.GetObjectField(TEXT("expect"));
		const auto Current = Expect(Target, true);
		for (const auto& Field : Current->Values)
		{
			FString Value;
			if (!Expected->TryGetStringField(Field.Key, Value) || Value != Field.Value->AsString())
			{
				return Fail(Error, TEXT("HLSL baseline changed. Refresh the target and its expected fields."));
			}
		}
		FString Body, Reason;
		if (!Operation.TryGetStringField(TEXT("value"), Body) || !Operation.TryGetStringField(TEXT("reason"), Reason)
			|| Reason.TrimStartAndEnd().IsEmpty() || Reason.Len() > 1024)
		{
			return Fail(Error, TEXT("Expected a new HLSL body and a short reason."));
		}
		FString Mode, Check;
		const bool bAlgorithm = Operation.HasField(TEXT("mode"));
		if (bAlgorithm && (!Operation.TryGetStringField(TEXT("mode"), Mode) || !Mode.Equals(TEXT("Algorithm"), ESearchCase::CaseSensitive)
			|| !Operation.TryGetStringField(TEXT("check"), Check)))
		{
			return Fail(Error, TEXT("Invalid HLSL mode or missing artist check."));
		}
		if (Operation.HasField(TEXT("material"))) { return Fail(Error, TEXT("Material edits are experiment-only.")); }
		if (bAlgorithm && Body.Equals(Target.Body, ESearchCase::CaseSensitive))
		{
			return Operation.HasField(TEXT("niagaraGraph")) || (System.GetOuter() == GetTransientPackage() && System.HasAnyFlags(RF_Transient))
				|| Fail(Error, TEXT("An unchanged comparison control cannot be applied."));
		}
		if (!ValidateBody(Target, Body, bAlgorithm ? &Check : nullptr, Error)) { return false; }

		// A System owns its scratch scripts. Only redirect this call, even when other stacks use the same asset.
		const FName Name = MakeUniqueObjectName(&System, UNiagaraScript::StaticClass(), *FString::Printf(TEXT("%s_AF"), *Target.Module->GetName()));
		auto* Copy = Cast<UNiagaraScript>(StaticDuplicateObject(Target.Module, &System, Name, RF_AllFlags & ~(RF_Public | RF_Standalone)));
		auto* Graph = Copy ? GraphOf(Copy) : nullptr;
		if (!Graph || Graph == Target.Graph || !Copy->IsIn(&System)) { return Fail(Error, TEXT("Cannot isolate the module graph.")); }
		Copy->SetFlags(RF_Transactional);
		if (Target.bCustom
#if !__has_include("NiagaraScriptAuthoringUtilities.h")
			|| Target.bFluid
#endif
		)
		{
			if (Target.bFluid) { FMetaData::CopyMetadata(Target.Module, Copy); }
			// Mirror SetCustomHlsl on the duplicated node. Never rebuild a hand-authored graph.
			auto* Local = SingleNode(Graph);
			const auto* Field = FindFProperty<FStrProperty>(UNiagaraNodeCustomHlsl::StaticClass(), TEXT("CustomHlsl"));
			if (!Local || !Local->IsIn(Copy) || Local == Target.Node || !Field || IsManaged(*Graph)
				|| !VisualEffectAutoFlowStatic::Body(*Local).Equals(Target.Body, ESearchCase::CaseSensitive))
			{
				return Fail(Error, TEXT("Could not identify a single isolated Custom HLSL node."));
			}
			Local->Modify();
			Field->SetPropertyValue_InContainer(Local, Body);
			static_cast<UNiagaraNodeFunctionCall*>(Local)->RefreshFromExternalChanges();
			Local->MarkNodeRequiresSynchronization(TEXT("AutoFlow custom algorithm"), true);
			Copy->PostEditChange();
		}
#if __has_include("NiagaraScriptAuthoringUtilities.h")
		else if (Target.bFluid)
		{
			FMetaData::CopyMetadata(Target.Module, Copy);
			if (!FNiagaraScriptAuthoringUtilities::UpdateDataInterfaceModuleHlsl(Copy, Body, Error)) { return false; }
		}
		else
		{
			FMetaData::CopyMetadata(Target.Graph, Graph);
			FNiagaraModuleAuthoringDefinition Def;
			if (!FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Copy, Def, Error)) { return false; }
			Def.Hlsl = Body;
			if (!FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Copy, Def, Error)) { return false; }
		}
#endif
		FString ReadBack;
		Graph = GraphOf(Copy);
		if (!Graph || !ReadBody(Copy, Graph, Target.bFluid, ReadBack) || !ReadBack.Equals(Body, ESearchCase::CaseSensitive) || Target.Module->GetPackage()->IsDirty())
		{
			return Fail(Error, TEXT("Isolated HLSL readback failed or the shared module changed."));
		}
		System.Modify();
		System.ScratchPadScripts.Add(Copy);
		Target.Call->Modify();
		Target.Call->FunctionScript = Copy;
		Target.Call->FunctionScriptAssetObjectPath = NAME_None;
		Target.Call->SelectedScriptVersion.Invalidate();
		Target.Call->RefreshFromExternalChanges();
		Target.Call->MarkNodeRequiresSynchronization(TEXT("AutoFlow local HLSL replacement"), true);
		return Target.Call->FunctionScript == Copy && Target.Call->GetFunctionScriptSource() == Copy->GetLatestSource()
			? true : Fail(Error, TEXT("Failed to bind the isolated script."));
	}
}
