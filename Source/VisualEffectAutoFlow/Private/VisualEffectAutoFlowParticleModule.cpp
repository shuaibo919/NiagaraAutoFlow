#include "VisualEffectAutoFlowParticleModule.h"

#include "Dom/JsonObject.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "NiagaraDataSetCompiledData.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#if __has_include("NiagaraScriptAuthoringUtilities.h")
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptAuthoringUtilities.h"
#include "NiagaraScriptSource.h"
#include "JsonObjectConverter.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"
#endif

namespace VisualEffectAutoFlowParticleModule
{
	static bool Fail(FString& Error, const FString& Message)
	{
		Error = Message;
		return false;
	}

	static FString TypeName(const FNiagaraTypeDefinition& Type)
	{
		if (Type == FNiagaraTypeDefinition::GetFloatDef()) { return TEXT("float"); }
		if (Type == FNiagaraTypeDefinition::GetVec2Def()) { return TEXT("float2"); }
		if (Type == FNiagaraTypeDefinition::GetVec3Def()) { return TEXT("float3"); }
		if (Type == FNiagaraTypeDefinition::GetVec4Def()) { return TEXT("float4"); }
		if (Type == FNiagaraTypeDefinition::GetColorDef()) { return TEXT("color"); }
		if (Type == FNiagaraTypeDefinition::GetPositionDef()) { return TEXT("position"); }
		if (Type == FNiagaraTypeDefinition::GetIntDef()) { return TEXT("int"); }
		if (Type == FNiagaraTypeDefinition::GetBoolDef()) { return TEXT("bool"); }
		return {};
	}

	static TMap<FString, FString> Attributes(const UNiagaraSystem& System, int32 Index)
	{
		TMap<FString, FString> Rows;
		const auto& Data = System.GetEmitterCompiledData();
		if (!Data.IsValidIndex(Index)) { return Rows; }
		for (const auto& Variable : Data[Index]->DataSetCompiledData.Variables)
		{
			FString Name = Variable.GetName().ToString();
			if (!Name.StartsWith(TEXT("Particles."))) { Name = TEXT("Particles.") + Name; }
			const FString Type = TypeName(Variable.GetType());
			if (!Type.IsEmpty() && !Name.StartsWith(TEXT("Particles.Previous.")) && Name != TEXT("Particles.UniqueID"))
			{
				Rows.Add(Name, Type);
			}
		}
		return Rows;
	}

	void Describe(UNiagaraSystem& System, FJsonObject& Graph)
	{
#if __has_include("NiagaraScriptAuthoringUtilities.h")
		Graph.SetBoolField(TEXT("canInsertModule"), true);
		TArray<TSharedPtr<FJsonValue>> Scripts;
		for (UNiagaraScript* Script : System.ScratchPadScripts)
		{
			FNiagaraModuleAuthoringDefinition D;
			FString Issue;
			if (!Script || !Script->IsIn(&System) || !FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, D, Issue)) { continue; }
			auto Row = FJsonObjectConverter::UStructToJsonObject(D);
			Row->SetStringField(TEXT("name"), Script->GetName());
			Scripts.Add(MakeShared<FJsonValueObject>(Row));
		}
		Graph.SetArrayField(TEXT("managedScratch"), MoveTemp(Scripts));
#else
		Graph.SetBoolField(TEXT("canInsertModule"), false);
#endif
		auto Entries = MakeShared<FJsonObject>();
		const auto& Handles = System.GetEmitterHandles();
		for (int32 I = 0; I < Handles.Num(); ++I)
		{
			if (!Handles[I].GetIsEnabled() || !Handles[I].GetEmitterData()) { continue; }
			auto Row = MakeShared<FJsonObject>();
			for (const auto& Pair : Attributes(System, I)) { Row->SetStringField(Pair.Key, Pair.Value); }
			Entries->SetObjectField(Handles[I].GetId().ToString(EGuidFormats::Digits), Row);
		}
		Graph.SetObjectField(TEXT("attributes"), Entries);
	}

#if __has_include("NiagaraScriptAuthoringUtilities.h")
	using FDefinition = FNiagaraModuleAuthoringDefinition;
	static bool Parse(const FJsonObject& Action, FDefinition& Definition, FString& Error)
	{
		FString Usage, Name;
		const bool bAnchored = Action.HasField(TEXT("beforeGuid"));
		FGuid Anchor;
		FString GuidText;
		if (bAnchored && (!Action.TryGetStringField(TEXT("beforeGuid"), GuidText) || !FGuid::ParseExact(GuidText, EGuidFormats::Digits, Anchor) || !Anchor.IsValid()))
		{
			return Fail(Error, TEXT("Expected beforeGuid of an existing module."));
		}
		if (Action.Values.Num() != (bAnchored ? 8 : 7) || !Action.TryGetStringField(TEXT("name"), Name) || Name.IsEmpty() || Name.Len() > 48
			|| !Action.TryGetStringField(TEXT("usage"), Usage)
			|| !Action.TryGetStringField(TEXT("hlsl"), Definition.Hlsl) || Definition.Hlsl.Len() > 32768)
		{
			return Fail(Error, TEXT("InsertModule requires name, usage, inputs, outputs and up to 32K characters of HLSL."));
		}
		for (const TCHAR C : Name)
		{
			if (C > 127 || (!FChar::IsAlnum(C) && C != '_')) { return Fail(Error, TEXT("Invalid scratch module name.")); }
		}
		if (Usage == TEXT("ParticleSpawnScript")) { Definition.AllowedUsages.Add(ENiagaraScriptUsage::ParticleSpawnScript); }
		else if (Usage == TEXT("ParticleUpdateScript")) { Definition.AllowedUsages.Add(ENiagaraScriptUsage::ParticleUpdateScript); }
		else { return Fail(Error, TEXT("InsertModule supports ParticleSpawnScript or ParticleUpdateScript.")); }
		TSet<FString> Outputs;
		for (int32 Direction = 0; Direction < 2; ++Direction)
		{
			const TArray<TSharedPtr<FJsonValue>>* Pins = nullptr;
			if (!Action.TryGetArrayField(Direction ? TEXT("outputs") : TEXT("inputs"), Pins) || Pins->Num() > 16)
			{
				return Fail(Error, TEXT("Expected up to 16 particle pins per direction."));
			}
			for (const auto& Value : *Pins)
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				auto& Pin = (Direction ? Definition.Outputs : Definition.Inputs).AddDefaulted_GetRef();
				if (!Value || !Value->TryGetObject(Row) || (*Row)->Values.Num() != 3
					|| !(*Row)->TryGetStringField(TEXT("name"), Pin.Name) || Pin.Name.Len() > 64
					|| !(*Row)->TryGetStringField(TEXT("type"), Pin.Type) || Pin.Type.Len() > 12
					|| !(*Row)->TryGetStringField(TEXT("attribute"), Pin.Variable) || Pin.Variable.Len() > 256
					|| (!Pin.Variable.StartsWith(TEXT("Particles."), ESearchCase::CaseSensitive)
						&& (Direction || !Pin.Variable.StartsWith(TEXT("User."), ESearchCase::CaseSensitive))))
				{
					return Fail(Error, TEXT("Expected Particles.* or a read-only User.* input."));
				}
				if (Direction) { Outputs.Add(Pin.Name); }
			}
		}
		return FNiagaraScriptAuthoringUtilities::ValidateDefinition(Definition, Error)
			&& VisualEffectAutoFlowHlslRules::ValidateInserted(Definition.Hlsl, Outputs, Error);
	}

	bool Validate(const FJsonObject& Action, FString& Error)
	{
		FDefinition Definition;
		return Parse(Action, Definition, Error);
	}

	static bool SamePins(const TArray<FNiagaraModuleAuthoringPin>& A, const TArray<FNiagaraModuleAuthoringPin>& B)
	{
		if (A.Num() != B.Num()) { return false; }
		for (int32 I = 0; I < A.Num(); ++I)
		{
			if (A[I].Name != B[I].Name || A[I].Type != B[I].Type || A[I].Variable != B[I].Variable) { return false; }
		}
		return true;
	}

	static bool Attach(UNiagaraSystem& System, const FDefinition& Definition, UNiagaraGraph* Graph,
		UNiagaraNodeOutput* Output, const FString& Label, int32 Index, FString& Error)
	{
		const FName LocalName(*Label);
		if (StaticFindObjectFast(UObject::StaticClass(), &System, LocalName)) { return Fail(Error, TEXT("Scratch module name already used.")); }
		// Build with the editor bridge in the transient package, then copy only the private
		// script and its managed graph metadata into the System. No shared module is saved.
		UPackage* Temp = GetTransientPackage();
		TStrongObjectPtr<UNiagaraScript> Draft(FNiagaraScriptAuthoringUtilities::CreateModuleScript(Temp,
			MakeUniqueObjectName(Temp, UNiagaraScript::StaticClass(), TEXT("AF_Draft")), Definition, Error));
		if (!Draft.IsValid()) { return false; }
		Draft->ClearFlags(RF_Public | RF_Standalone);
		auto* Local = Cast<UNiagaraScript>(StaticDuplicateObject(Draft.Get(), &System, LocalName, RF_AllFlags & ~(RF_Public | RF_Standalone | RF_Transient)));
		auto* DraftSource = Cast<UNiagaraScriptSource>(Draft->GetLatestSource());
		auto* LocalSource = Local ? Cast<UNiagaraScriptSource>(Local->GetLatestSource()) : nullptr;
		if (!DraftSource || !LocalSource || !LocalSource->NodeGraph || !LocalSource->NodeGraph->IsIn(Local))
		{
			return Fail(Error, TEXT("Failed to create a private particle graph."));
		}
		FMetaData::CopyMetadata(DraftSource->NodeGraph.Get(), LocalSource->NodeGraph.Get());
		Local->SetFlags(RF_Transactional);
		System.Modify();
		System.ScratchPadScripts.Add(Local);
		Graph->Modify();
		Output->Modify();
		auto* Call = FNiagaraStackGraphUtilities::AddScriptModuleToStack(Local, *Output, Index, Label);
		if (!Call || Call->FunctionScript != Local || !Call->IsIn(&System))
		{
			return Fail(Error, TEXT("Failed to attach particle module."));
		}
		Call->MarkNodeRequiresSynchronization(TEXT("AutoFlow particle module"), true);
		return true;
	}

	static bool Rewrite(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		FString Label, Body, Id;
		Action.TryGetStringField(TEXT("emitterId"), Id);
		if (!Action.TryGetStringField(TEXT("name"), Label) || !Action.TryGetStringField(TEXT("hlsl"), Body)
			|| Body.IsEmpty() || Body.Len() > 32768 || Label.Len() > 128) { return Fail(Error, TEXT("Expected scratch name and HLSL.")); }
		for (UNiagaraScript* Script : System.ScratchPadScripts)
		{
			if (!Script || !Script->IsIn(&System) || Script->GetName() != Label) { continue; }
			FDefinition Definition;
			if (!FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Definition, Error)) { return false; }
			if (!Id.IsEmpty())
			{
				// A review action may only change a private module used in the selected emitter.
				bool bFound = false;
				for (const auto& Handle : System.GetEmitterHandles())
				{
					const auto* Data = Handle.GetEmitterData();
					auto* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource.Get()) : nullptr;
					if (!Source || !Source->NodeGraph) { continue; }
					for (UEdGraphNode* Node : Source->NodeGraph->Nodes)
					{
						auto* Call = Cast<UNiagaraNodeFunctionCall>(Node);
						if (!Call || Call->FunctionScript != Script) { continue; }
						if (Id != Handle.GetId().ToString(EGuidFormats::Digits)) { return Fail(Error, TEXT("Scratch is used outside the selected emitter.")); }
						bFound = true;
					}
				}
				if (!bFound) { return Fail(Error, TEXT("No local scratch call in this emitter.")); }
			}
			const bool bSame = Definition.Hlsl.Equals(Body, ESearchCase::CaseSensitive);
			if (bVerify) { return bSame || Fail(Error, TEXT("Rewritten scratch body changed.")); }
			if (bSame) { return Fail(Error, TEXT("Scratch body is unchanged.")); }
			TSet<FString> Outputs;
			for (const auto& Pin : Definition.Outputs) { Outputs.Add(Pin.Name); }
			if (!VisualEffectAutoFlowHlslRules::ValidateInserted(Body, Outputs, Error)) { return false; }
			Definition.Hlsl = Body;
			Script->Modify();
			return FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Script, Definition, Error);
		}
		return Fail(Error, TEXT("No managed scratch module: ") + Label);
	}

	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		FDefinition Definition;
		if (Action.GetStringField(TEXT("op")) == TEXT("RewriteScratch")) { return Rewrite(System, Action, bVerify, Error); }
		if (!Parse(Action, Definition, Error)) { return false; }
		const FString Emitter = Action.GetStringField(TEXT("emitterId"));
		const auto& Handles = System.GetEmitterHandles();
		const int32 Index = Handles.IndexOfByPredicate([&](const FNiagaraEmitterHandle& Handle)
		{
			return Handle.GetIsEnabled() && Handle.GetId().ToString(EGuidFormats::Digits) == Emitter;
		});
		const auto* Data = Handles.IsValidIndex(Index) ? Handles[Index].GetEmitterData() : nullptr;
		auto* Source = Data ? Cast<UNiagaraScriptSource>(Data->GraphSource.Get()) : nullptr;
		auto* Graph = Source ? Source->NodeGraph.Get() : nullptr;
		if (!Graph || !Graph->IsIn(&System)) { return Fail(Error, TEXT("No system-owned emitter graph.")); }
		auto Layout = Attributes(System, Index);
		TArray<FNiagaraVariable> Parameters;
		System.GetExposedParameters().GetParameters(Parameters);
		for (const auto& Param : Parameters)
		{
			const FString UserName = Param.GetName().ToString();
			Layout.Add(UserName.StartsWith(TEXT("User.")) ? UserName : TEXT("User.") + UserName, TypeName(Param.GetType()));
		}
		for (const auto* Pins : { &Definition.Inputs, &Definition.Outputs })
		{
			for (const auto& Pin : *Pins)
			{
				// AF_* attributes can be introduced by another ordered module in this patch.
				// A lifetime-local value may disappear from the final buffer after dead-store elimination.
				if (!Layout.Contains(Pin.Variable) && Pin.Variable.StartsWith(TEXT("Particles.AF_"), ESearchCase::CaseSensitive)) { continue; }
				if (Layout.FindRef(Pin.Variable) != Pin.Type)
				{
					return Fail(Error, TEXT("No matching compiled particle attribute: ") + Pin.Variable + TEXT(" / ") + Pin.Type);
				}
			}
		}
		UNiagaraNodeOutput* Output = nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			auto* End = Cast<UNiagaraNodeOutput>(Node);
			if (!End || (End->GetUsage() != Definition.AllowedUsages[0] && !(End->GetUsage() == ENiagaraScriptUsage::ParticleSpawnScriptInterpolated
				&& Definition.AllowedUsages[0] == ENiagaraScriptUsage::ParticleSpawnScript))) { continue; }
			if (Output) { return Fail(Error, TEXT("Ambiguous particle stack.")); }
			Output = End;
		}
		if (!Output) { return Fail(Error, TEXT("Particle stack not found.")); }
		int32 Placement = INDEX_NONE;
		FString Before;
		TArray<UNiagaraNodeFunctionCall*> Modules;
		if (Action.TryGetStringField(TEXT("beforeGuid"), Before))
		{
			TArray<UNiagaraNode*> Ordered;
			Graph->BuildTraversal(Ordered, Output->GetUsage(), Output->GetUsageId());
			for (auto* Node : Ordered)
			{
				auto* Call = Cast<UNiagaraNodeFunctionCall>(Node);
				if (Call && Call->FunctionScript && Call->FunctionScript->GetUsage() == ENiagaraScriptUsage::Module)
				{
					if (Call->NodeGuid.ToString(EGuidFormats::Digits).Equals(Before, ESearchCase::IgnoreCase)) { Placement = Modules.Num(); }
					Modules.Add(Call);
				}
			}
			if (Placement == INDEX_NONE) { return Fail(Error, TEXT("Anchor not found in the requested particle stack.")); }
		}
		const FString Label = TEXT("AF_") + Action.GetStringField(TEXT("name"));
		const FName LocalName(*Label);
		if (bVerify)
		{
			TArray<UNiagaraNode*> Nodes;
			Graph->BuildTraversal(Nodes, Output->GetUsage(), Output->GetUsageId());
			int32 Matches = 0;
			for (auto* Node : Nodes)
			{
				const auto* Call = Cast<UNiagaraNodeFunctionCall>(Node);
				auto* Script = Call ? Call->FunctionScript.Get() : nullptr;
				if (!Script || Script->GetFName() != LocalName || !Call->IsNodeEnabled() || !Script->IsIn(&System)
					|| !System.ScratchPadScripts.Contains(Script)) { continue; }
				if (Placement != INDEX_NONE && (Placement == 0 || Modules[Placement - 1] != Call))
				{
					return Fail(Error, TEXT("Scratch must be immediately before its anchor."));
				}
				FDefinition Read;
				if (!FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Read, Error)) { return false; }
				if (!Read.Hlsl.Equals(Definition.Hlsl, ESearchCase::CaseSensitive) || Definition.AllowedUsages != Read.AllowedUsages
					|| !SamePins(Definition.Inputs, Read.Inputs) || !SamePins(Definition.Outputs, Read.Outputs))
				{
					return Fail(Error, TEXT("Scratch algorithm or attribute links changed."));
				}
				++Matches;
			}
			return Matches == 1 || Fail(Error, TEXT("Expected one enabled local particle module: ") + Label);
		}

		return Attach(System, Definition, Graph, Output, Label, Placement, Error);
	}
#else
	bool Validate(const FJsonObject&, FString& Error) { return Fail(Error, TEXT("Missing Niagara script authoring bridge.")); }
	bool Execute(UNiagaraSystem&, const FJsonObject& Action, bool, FString& Error) { return Validate(Action, Error); }
#endif
}
