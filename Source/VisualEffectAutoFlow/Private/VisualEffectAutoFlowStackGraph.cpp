#include "VisualEffectAutoFlowStackGraph.h"

#include "Dom/JsonObject.h"
#include "EdGraph/EdGraphPin.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeInput.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraValidationRules.h"
#include "UObject/StructOnScope.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"

namespace VisualEffectAutoFlowStackGraph
{
	using FMode = UNiagaraStackFunctionInput::EValueMode;
	using FInput = UNiagaraStackFunctionInput;
	using FModule = UNiagaraStackModuleItem;

	static bool Fail(FString& Error, const FString& Reason)
	{
		Error = Reason;
		return false;
	}

	static bool Allowed(ENiagaraScriptUsage Usage)
	{
		return Usage == ENiagaraScriptUsage::EmitterSpawnScript || Usage == ENiagaraScriptUsage::EmitterUpdateScript
			|| Usage == ENiagaraScriptUsage::ParticleSpawnScript || Usage == ENiagaraScriptUsage::ParticleSpawnScriptInterpolated
			|| Usage == ENiagaraScriptUsage::ParticleUpdateScript;
	}

	// Keep a data-only view model alive while using stack entries. Rapid iteration overrides
	// may be propagated to several scripts by SetLocalValue. All of them must be owned here.
	struct FStack
	{
		TSharedPtr<FNiagaraSystemViewModel> Model;
		struct FEntry { FGuid Emitter; FModule* Item; };
		TArray<FEntry> Modules;

		bool Gather(UNiagaraSystem& System)
		{
			TArray<UNiagaraScript*> Scripts{ System.GetSystemSpawnScript(), System.GetSystemUpdateScript() };
			for (const auto& Handle : System.GetEmitterHandles())
			{
				if (const auto* Data = Handle.GetEmitterData()) { Data->GetScripts(Scripts, false); }
			}
			for (auto* Script : Scripts) { if (!Script || !Script->IsIn(&System)) { return false; } }
			FNiagaraSystemViewModelOptions Options;
			Options.bCanModifyEmittersFromTimeline = false;
			Options.bCanAutoCompile = false;
			Options.bCanSimulate = false;
			Options.bIsForDataProcessingOnly = true;
			Options.MessageLogGuid = System.GetAssetGuid();
			Model = MakeShared<FNiagaraSystemViewModel>();
			Model->Initialize(System, Options);
			for (const auto& Emitter : Model->GetEmitterHandleViewModels())
			{
				const auto* Handle = Emitter->GetEmitterHandle();
				if (!Handle || !Handle->GetIsEnabled() || !Handle->GetEmitterData() || !Emitter->GetEmitterStackViewModel()) { continue; }
				for (FModule* Item : NiagaraValidation::GetStackEntries<FModule>(Emitter->GetEmitterStackViewModel()))
				{
					auto& Node = Item->GetModuleNode();
					auto* Output = Item->GetOutputNode();
					if (!Node.NodeGuid.IsValid() || !Output || !Allowed(Output->GetUsage())
						|| !Node.IsIn(&System) || !Output->IsIn(&System) || Node.GetGraph() != Output->GetGraph()) { continue; }
					Modules.Add(FEntry{Handle->GetId(), Item});
				}
			}
			return true;
		}

		FModule* Find(const FString& Emitter, const FString& Guid) const
		{
			FGuid EmitterId, NodeId;
			if (!FGuid::ParseExact(Emitter, EGuidFormats::Digits, EmitterId) || !FGuid::ParseExact(Guid, EGuidFormats::Digits, NodeId)) { return nullptr; }
			FModule* Match = nullptr;
			for (const auto& Entry : Modules)
			{
				if (Entry.Emitter != EmitterId || Entry.Item->GetModuleNode().NodeGuid != NodeId) { continue; }
				if (Match) { return nullptr; }
				Match = Entry.Item;
			}
			return Match;
		}
	};

	static int32 Width(const FNiagaraTypeDefinition& Type)
	{
		if (Type == FNiagaraTypeDefinition::GetFloatDef() || Type == FNiagaraTypeDefinition::GetIntDef()) { return 1; }
		if (Type == FNiagaraTypeDefinition::GetVec2Def()) { return 2; }
		if (Type == FNiagaraTypeDefinition::GetVec3Def()) { return 3; }
		if (Type == FNiagaraTypeDefinition::GetVec4Def() || Type == FNiagaraTypeDefinition::GetColorDef()) { return 4; }
		return 0;
	}

	static TArray<FInput*> Inputs(FModule& Module)
	{
		TArray<FInput*> Result;
		Module.GetUnfilteredChildrenOfType(Result, true);
		Result.RemoveAll([&](FInput* Input)
		{
			return !IsValid(Input) || Input->IsFinalized() || Input->GetInputFunctionCallNodePtr() != &Module.GetModuleNode()
				|| Input->GetInputParameterHandlePath().Num() != 1 || !Input->GetInputParameterHandle().IsModuleHandle()
				|| Input->IsStaticParameter() || !Input->GetShouldPassFilterForVisibleCondition()
				|| (Input->GetHasEditCondition() && !Input->GetEditConditionEnabled())
				|| !Input->GetIsEnabledAndOwnerIsEnabled() || Width(Input->GetInputType()) == 0
				|| (Input->GetValueMode() != FMode::Local && Input->GetValueMode() != FMode::Linked);
		});
		return Result;
	}

	static TArray<FNiagaraVariableBase> Available(FInput& Input)
	{
		TArray<FNiagaraVariableBase> Result;
		FInput::FGetAvailableParameterArgs Args;
		Args.bIncludeConversionScripts = false;
		TSet<FInput::FNiagaraAvailableParameterInfo> Choices;
		Input.GetAvailableParameters(Choices, Args);
		for (const auto& Choice : Choices)
		{
			if (!Choice.ConversionScript && Choice.Variable.GetType() == Input.GetInputType()
				&& Choice.Variable.GetName().ToString().StartsWith(TEXT("Particles.")))
			{
				Result.Add(Choice.Variable);
			}
		}
		Result.Sort([](const FNiagaraVariableBase& L, const FNiagaraVariableBase& R) { return L.GetName().LexicalLess(R.GetName()); });
		return Result;
	}

	static bool Local(FInput& Input, TArray<double>& Values)
	{
		if (Input.GetValueMode() != FMode::Local) { return false; }
		const auto& Type = Input.GetInputType();
		const auto Data = Input.GetLocalValueStruct();
		const int32 N = Width(Type);
		if (!Data || !N || Data->GetStruct() != Type.GetStruct() || !Data->GetStructMemory()
			|| int32(sizeof(float)) * N != Type.GetStruct()->GetStructureSize()) { return false; }
		if (Type == FNiagaraTypeDefinition::GetIntDef())
		{
			Values.Add(reinterpret_cast<const FNiagaraInt32*>(Data->GetStructMemory())->Value);
		}
		else
		{
			float Components[4];
			FMemory::Memcpy(Components, Data->GetStructMemory(), N * sizeof(float));
			for (int32 I = 0; I < N; ++I)
			{
				if (!FMath::IsFinite(Components[I])) { return false; }
				Values.Add(Components[I]);
			}
		}
		return true;
	}

	static bool SetInput(FInput& Input, const FJsonObject& Action, bool bWrite, FString& Error)
	{
		TArray<double> Current, Desired;
		const auto& Type = Input.GetInputType();
		const bool bInteger = Type == FNiagaraTypeDefinition::GetIntDef();
		const auto Limits = Input.GetInputWidgetCustomization();
		if (!Local(Input, Current)) { return Fail(Error, TEXT("SetInput requires a direct, local numeric input.")); }
		const auto Value = Action.TryGetField(TEXT("value"));
		if (!Value || (Current.Num() > 1 && (Value->Type != EJson::Array || Value->AsArray().Num() != Current.Num())))
		{
			return Fail(Error, TEXT("SetInput value has a different dimension from its target."));
		}
		for (int32 I = 0; I < Current.Num(); ++I)
		{
			const auto& Part = Current.Num() == 1 ? Value : Value->AsArray()[I];
			double X;
			if (!Part || Part->Type != EJson::Number || !Part->TryGetNumber(X) || !FMath::IsFinite(X) || FMath::Abs(X) > 1.e6
				|| (bInteger && X != int32(X))
				|| (Current.Num() == 1 && ((Limits.bHasMinValue && float(X) < Limits.MinValue) || (Limits.bHasMaxValue && float(X) > Limits.MaxValue))))
			{
				return Fail(Error, TEXT("SetInput requires finite components within +/-1e6, declared limits and the target numeric type."));
			}
			Desired.Add(bInteger ? X : double(float(X)));
		}
		if (!bWrite) { return Current == Desired || Fail(Error, TEXT("Local module value differs from the saved operation.")); }
		if (Current == Desired) { return Fail(Error, TEXT("SetInput would leave the input unchanged.")); }
		auto Next = MakeShared<FStructOnScope>(Type.GetStruct());
		if (bInteger) { reinterpret_cast<FNiagaraInt32*>(Next->GetStructMemory())->Value = int32(Desired[0]); }
		else
		{
			float Components[4];
			for (int32 I = 0; I < Desired.Num(); ++I) { Components[I] = float(Desired[I]); }
			FMemory::Memcpy(Next->GetStructMemory(), Components, Desired.Num() * sizeof(float));
		}
		Input.SetLocalValue(Next);
		TArray<double> After;
		return (Local(Input, After) && After == Desired) || Fail(Error, TEXT("Local module value readback failed."));
	}

	static UEdGraphPin* MapPin(UNiagaraNode& Node, EEdGraphPinDirection Direction)
	{
		UEdGraphPin* Match = nullptr;
		for (auto* Pin : Node.Pins)
		{
			if (!Pin || Pin->Direction != Direction || !Node.IsParameterMapPin(Pin)) { continue; }
			if (Match) { return nullptr; }
			Match = Pin;
		}
		return Match;
	}

	// Follow the explicit parameter-map spine. Each outgoing fan-out feeds the next
	// module's entire group, including any override map, linked inputs and reads.
	static bool Move(FModule& Module, FModule* Before, bool bWrite, FString& Error)
	{
		auto* Output = Module.GetOutputNode();
		auto* Graph = Output->GetNiagaraGraph();
		if (Before && (Before == &Module || Before->GetOutputNode() != Output))
		{
			return Fail(Error, TEXT("MoveModule requires a distinct anchor in the same stack."));
		}
		TArray<UNiagaraNode*> Path;
		TSet<UNiagaraNode*> Seen;
		UNiagaraNode* Node = Output;
		while (Node && !Seen.Contains(Node) && Node->GetGraph() == Graph)
		{
			Seen.Add(Node);
			if (Node == Output || Node->IsA<UNiagaraNodeFunctionCall>() || Node->IsA<UNiagaraNodeInput>()) { Path.Insert(Node, 0); }
			if (Node->IsA<UNiagaraNodeInput>()) { break; }
			auto* Pin = MapPin(*Node, EGPD_Input);
			Node = Pin && Pin->LinkedTo.Num() == 1 && Pin->LinkedTo[0] ? Cast<UNiagaraNode>(Pin->LinkedTo[0]->GetOwningNode()) : nullptr;
		}
		const int32 Start = Path.IndexOfByKey(&Module.GetModuleNode());
		UNiagaraNode* Anchor = Before ? static_cast<UNiagaraNode*>(&Before->GetModuleNode()) : static_cast<UNiagaraNode*>(Output);
		const int32 End = Path.IndexOfByKey(Anchor);
		if (!Node || !Node->IsA<UNiagaraNodeInput>() || Start < 1 || End < 1 || Start >= Path.Num() - 1)
		{
			return Fail(Error, TEXT("Expected one complete linear stack between an input and output."));
		}
		if (!bWrite) { return Start + 1 == End || Fail(Error, TEXT("Moved module is no longer immediately before its anchor.")); }
		if (Start + 1 == End || !Module.CanMoveAndDelete())
		{
			return Fail(Error, TEXT("Module is inherited or already at this position."));
		}
		UEdGraphPin* Pins[] = {MapPin(*Path[Start-1], EGPD_Output), MapPin(*Path[Start], EGPD_Output), MapPin(*Path[End-1], EGPD_Output)};
		TArray<UEdGraphPin*> Edges[3];
		for (int32 I = 0; I < 3; ++I)
		{
			if (!Pins[I] || Pins[I]->LinkedTo.IsEmpty()) { return Fail(Error, TEXT("Disconnected module group.")); }
			for (auto* Pin : Pins[I]->LinkedTo)
			{
				auto* Owner = Pin ? Cast<UNiagaraNode>(Pin->GetOwningNode()) : nullptr;
				if (!Owner || Owner->GetGraph() != Graph || MapPin(*Owner, EGPD_Input) != Pin
					|| Pin->LinkedTo.Num() != 1 || Pin->LinkedTo[0] != Pins[I])
				{
					return Fail(Error, TEXT("Unsafe parameter-map fan-out."));
				}
				Edges[I].Add(Pin);
			}
		}

		// Same graph and same script: rapid iteration parameter names remain unchanged.
		Graph->Modify();
		for (int32 I = 0; I < 3; ++I)
		{
			Pins[I]->GetOwningNode()->Modify();
			for (auto* Pin : Edges[I])
			{
				Pin->GetOwningNode()->Modify();
				Pins[I]->BreakLinkTo(Pin);
			}
		}
		for (int32 I = 0; I < 3; ++I)
		{
			for (auto* Pin : Edges[(I+1)%3]) { Pins[I]->MakeLinkTo(Pin); }
		}
		for (int32 I = 0; I < 3; ++I)
		{
			Pins[I]->GetOwningNode()->PinConnectionListChanged(Pins[I]);
			for (auto* Pin : Edges[I]) { Pin->GetOwningNode()->PinConnectionListChanged(Pin); }
		}
		Module.GetModuleNode().MarkNodeRequiresSynchronization(TEXT("AutoFlow reorder module"), true);
		return Move(Module, Before, false, Error);
	}

	static bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bWrite, FString& Error)
	{
		FString Op, Emitter, Guid;
		FStack Stack;
		if (!Action.TryGetStringField(TEXT("op"), Op) || !Action.TryGetStringField(TEXT("emitterId"), Emitter)
			|| !Action.TryGetStringField(TEXT("nodeGuid"), Guid) || !Stack.Gather(System))
		{
			return Fail(Error, TEXT("Missing module identity or non-local simulation scripts."));
		}
		auto* Item = Stack.Find(Emitter, Guid);
		if (!Item) { return Fail(Error, TEXT("Missing or ambiguous module in emitter or particle stack.")); }
		auto& Node = Item->GetModuleNode();
		if (Op == TEXT("SetModuleEnabled"))
		{
			bool bEnabled;
			if (!Action.HasTypedField<EJson::Boolean>(TEXT("enabled")) || !Action.TryGetBoolField(TEXT("enabled"), bEnabled))
			{
				return Fail(Error, TEXT("Expected a boolean enabled state."));
			}
			if (bWrite)
			{
				if (bEnabled == Node.IsNodeEnabled()) { return Fail(Error, TEXT("Module already in requested state.")); }
				Item->SetEnabled(bEnabled);
			}
			return bEnabled == Node.IsNodeEnabled() || Fail(Error, TEXT("Module enabled state mismatch."));
		}
		if (Op == TEXT("MoveModule"))
		{
			FString Before;
			if (!Action.HasTypedField<EJson::String>(TEXT("beforeGuid")) || !Action.TryGetStringField(TEXT("beforeGuid"), Before))
			{
				return Fail(Error, TEXT("Expected beforeGuid or an empty string for the last position."));
			}
			auto* Anchor = Before.IsEmpty() ? nullptr : Stack.Find(Emitter, Before);
			if (!Before.IsEmpty() && !Anchor) { return Fail(Error, TEXT("Anchor missing or ambiguous.")); }
			return Move(*Item, Anchor, bWrite, Error);
		}
		FString Name;
		if (!Action.TryGetStringField(TEXT("input"), Name)) { return Fail(Error, TEXT("Expected input name.")); }
		FInput* Target = nullptr;
		for (auto* Input : Inputs(*Item))
		{
			if (!Name.Equals(Input->GetInputParameterHandle().GetParameterHandleString().ToString(), ESearchCase::CaseSensitive)) { continue; }
			if (Target) { return Fail(Error, TEXT("Ambiguous input name.")); }
			Target = Input;
		}
		if (!Target) { return Fail(Error, TEXT("Missing, hidden or unsupported numeric module input: ") + Name); }
		if (Op == TEXT("SetInput")) { return SetInput(*Target, Action, bWrite, Error); }
		FString Attribute;
		if (Op != TEXT("LinkInput") || !Action.TryGetStringField(TEXT("attribute"), Attribute))
		{
			return Fail(Error, TEXT("Expected LinkInput and a particle attribute."));
		}
		const ENiagaraScriptUsage Usage = Item->GetOutputNode()->GetUsage();
		if (Usage == ENiagaraScriptUsage::EmitterSpawnScript || Usage == ENiagaraScriptUsage::EmitterUpdateScript)
		{
			return Fail(Error, TEXT("Particle attributes require a particle stack."));
		}
		const auto Choices = Available(*Target);
		const auto* Match = Choices.FindByPredicate([&](const auto& Var)
		{
			return Attribute.Equals(Var.GetName().ToString(), ESearchCase::CaseSensitive);
		});
		if (!Match) { return Fail(Error, TEXT("Attribute is not available at this point in the stack with the same type.")); }
		auto Linked = [&] { return Target->GetValueMode() == FMode::Linked && Target->GetLinkedParameterValue() == *Match; };
		if (bWrite)
		{
			if (Linked()) { return Fail(Error, TEXT("Input is already linked to this attribute.")); }
			Target->SetLinkedParameterValue(*Match);
		}
		return Linked() || Fail(Error, TEXT("Linked input readback failed."));
	}

	bool Apply(UNiagaraSystem& System, const FJsonObject& Action, FString& Error)
	{
		return Execute(System, Action, true, Error);
	}

	bool Verify(UNiagaraSystem& System, const FJsonObject& Action, FString& Error)
	{
		return Execute(System, Action, false, Error);
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System)
	{
		auto Result = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Rows;
		FStack Stack;
		if (!Stack.Gather(System)) { Result->SetStringField(TEXT("error"), TEXT("Non-local simulation scripts.")); }
		for (const auto& Entry : Stack.Modules)
		{
			auto& Item = *Entry.Item;
			auto& Node = Item.GetModuleNode();
			auto* Output = Item.GetOutputNode();
			auto Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("emitterId"), Entry.Emitter.ToString(EGuidFormats::Digits));
			Row->SetStringField(TEXT("nodeGuid"), Node.NodeGuid.ToString(EGuidFormats::Digits));
			Row->SetStringField(TEXT("usage"), StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(int64(Output->GetUsage())));
			Row->SetStringField(TEXT("usageId"), Output->GetUsageId().ToString(EGuidFormats::Digits));
			Row->SetStringField(TEXT("modulePath"), Node.FunctionScript ? Node.FunctionScript->GetPathName() : FString());
			Row->SetStringField(TEXT("name"), Node.GetFunctionName());
			Row->SetNumberField(TEXT("index"), Item.GetModuleIndex());
			Row->SetBoolField(TEXT("enabled"), Node.IsNodeEnabled());
			Row->SetBoolField(TEXT("canMove"), Item.CanMoveAndDelete());
			TArray<TSharedPtr<FJsonValue>> Parameters;
			for (auto* Input : Inputs(Item))
			{
				auto Parameter = MakeShared<FJsonObject>();
				Parameter->SetStringField(TEXT("input"), Input->GetInputParameterHandle().GetParameterHandleString().ToString());
				Parameter->SetStringField(TEXT("type"), Input->GetInputType().GetName());
				TArray<double> Values;
				const bool bLocal = Local(*Input, Values);
				Parameter->SetBoolField(TEXT("canSet"), bLocal);
				if (bLocal && Values.Num() == 1)
				{
					const auto Limits = Input->GetInputWidgetCustomization();
					Parameter->SetNumberField(TEXT("value"), Values[0]);
					if (Limits.bHasMinValue) { Parameter->SetNumberField(TEXT("min"), Limits.MinValue); }
					if (Limits.bHasMaxValue) { Parameter->SetNumberField(TEXT("max"), Limits.MaxValue); }
				}
				else if (bLocal)
				{
					TArray<TSharedPtr<FJsonValue>> Vector;
					for (double X : Values) { Vector.Add(MakeShared<FJsonValueNumber>(X)); }
					Parameter->SetArrayField(TEXT("value"), MoveTemp(Vector));
				}
				else if (Input->GetValueMode() == FMode::Linked)
				{
					Parameter->SetStringField(TEXT("attribute"), Input->GetLinkedParameterValue().GetName().ToString());
				}
				TArray<TSharedPtr<FJsonValue>> Links;
				if (Output->GetUsage() != ENiagaraScriptUsage::EmitterSpawnScript && Output->GetUsage() != ENiagaraScriptUsage::EmitterUpdateScript)
				{
					for (const auto& Var : Available(*Input)) { Links.Add(MakeShared<FJsonValueString>(Var.GetName().ToString())); }
				}
				Parameter->SetArrayField(TEXT("links"), MoveTemp(Links));
				Parameters.Add(MakeShared<FJsonValueObject>(Parameter));
			}
			Row->SetArrayField(TEXT("inputs"), MoveTemp(Parameters));
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Result->SetArrayField(TEXT("modules"), MoveTemp(Rows));
		return Result;
	}
}
