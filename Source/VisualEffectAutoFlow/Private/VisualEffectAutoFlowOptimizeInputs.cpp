#include "VisualEffectAutoFlowOptimizeInputs.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "Dom/JsonObject.h"
#include "Misc/PackageName.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "NiagaraValidationRules.h"
#include "UObject/StructOnScope.h"
#include "ViewModels/Stack/NiagaraStackFunctionInput.h"
#include "ViewModels/Stack/NiagaraStackModuleItem.h"

namespace VisualEffectAutoFlowOptimizeInputs
{
	using FInput = UNiagaraStackFunctionInput;
	using FMode = FInput::EValueMode;
	using FModule = UNiagaraStackModuleItem;
	using FType = FNiagaraTypeDefinition;

	static bool Fail(FString& Error, const FString& Reason)
	{
		Error = Reason;
		return false;
	}

	static FString Field(const FJsonObject& Object, const TCHAR* Name)
	{
		FString Value;
		if (Object.HasTypedField<EJson::String>(Name)) { Object.TryGetStringField(Name, Value); }
		return Value;
	}

	struct FEntry
	{
		FGuid EmitterId;
		FModule* Item;
	};

	// Keep the model alive until the operation finishes. Rebuild after each edit because
	// switch changes and dynamic inputs can invalidate unrelated entries in this tree.
	struct FContext
	{
		TSharedPtr<FNiagaraSystemViewModel> Model;
		TArray<FEntry> Entries;

		bool Initialize(UNiagaraSystem& System)
		{
			// Stack edits can propagate rapid iteration values into all affected scripts.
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
				auto* View = Emitter->GetEmitterStackViewModel();
				if (!Handle || !View || !Handle->GetEmitterData() || !Handle->GetIsEnabled()) { continue; }
				for (auto* Item : NiagaraValidation::GetStackEntries<FModule>(View))
				{
					if (!IsValid(Item) || Item->IsFinalized()) { continue; }
					auto& Node = Item->GetModuleNode();
					auto* Output = Item->GetOutputNode();
					if (!Node.NodeGuid.IsValid() || !Node.IsIn(&System) || !Output || !Output->IsIn(&System)
						|| Node.GetGraph() != Output->GetGraph()) { continue; }
					Entries.Add(FEntry{Handle->GetId(), Item});
				}
			}
			return true;
		}
	};

	static int32 FloatWidth(const FType& Type)
	{
		if (Type == FType::GetFloatDef()) { return 1; }
		if (Type == FType::GetVec2Def()) { return 2; }
		if (Type == FType::GetVec3Def() || Type == FType::GetPositionDef()) { return 3; }
		if (Type == FType::GetVec4Def() || Type == FType::GetColorDef() || Type == FType::GetQuatDef()) { return 4; }
		return 0;
	}

	static TArray<FInput*> Inputs(FModule& Item)
	{
		TArray<FInput*> Values;
		Item.GetUnfilteredChildrenOfType(Values, true);
		Values.RemoveAll([&](FInput* Input)
		{
			if (!IsValid(Input) || Input->IsFinalized() || !Input->GetInputFunctionCallNodePtr()) { return true; }
			auto* Node = Input->GetInputFunctionCallNodePtr();
			const auto Type = Input->GetInputType().RemoveStaticDef();
			if (Node->GetGraph() != Item.GetModuleNode().GetGraph() || (!Type.IsEnum() && Type != FType::GetBoolDef()
				&& Type != FType::GetIntDef() && FloatWidth(Type) == 0)) { return true; }
			const auto& Path = Input->GetInputParameterHandlePath();
			return Path.IsEmpty() || (Path.Num() == 1 && Input->GetInputFunctionCallNodePtr() != &Item.GetModuleNode());
		});
		return Values;
	}

	static FString PathFor(const FInput& Input)
	{
		const auto& Path = Input.GetInputParameterHandlePath();
		// Niagara walks from the inner dynamic input out to its parent, then appends the leaf.
		FString Result;
		for (int32 I = Path.Num() - 2; I >= 0; --I) { Result += Path[I].GetParameterHandleString().ToString() + TEXT("/"); }
		return Result + Path.Last().GetParameterHandleString().ToString();
	}

	static bool Decode(const FType& Type, const FJsonValue& Value, FStructOnScope& Dest)
	{
		auto* Memory = Dest.GetStructMemory();
		if (!Memory || !Type.GetScriptStruct() || Dest.GetStruct() != Type.GetStruct()) { return false; }
		const int32 Size = Type.GetStruct()->GetStructureSize();
		if (Type == FType::GetBoolDef())
		{
			if (Value.Type != EJson::Boolean || Size != int32(sizeof(FNiagaraBool))) { return false; }
			reinterpret_cast<FNiagaraBool*>(Memory)->SetValue(Value.AsBool());
			return true;
		}
		if (Type == FType::GetIntDef() || Type.IsEnum())
		{
			int32 Integer;
			if (Size != int32(sizeof(int32))) { return false; }
			if (Type.IsEnum())
			{
				if (Value.Type != EJson::String) { return false; }
				const int32 Index = Type.GetEnum()->GetIndexByNameString(Value.AsString());
				if (Index == INDEX_NONE || Type.GetEnum()->HasMetaData(TEXT("Hidden"), Index)
					|| Type.GetEnum()->GetNameStringByIndex(Index).EndsWith(TEXT("_MAX"))) { return false; }
				const int64 EnumValue = Type.GetEnum()->GetValueByIndex(Index);
				if (EnumValue < MIN_int32 || EnumValue > MAX_int32) { return false; }
				Integer = int32(EnumValue);
			}
			else
			{
				double Number;
				if (Value.Type != EJson::Number || !Value.TryGetNumber(Number) || !FMath::IsFinite(Number)
					|| Number < MIN_int32 || Number > MAX_int32 || Number != int32(Number)) { return false; }
				Integer = int32(Number);
			}
			FMemory::Memcpy(Memory, &Integer, sizeof(Integer));
			return true;
		}
		const int32 N = FloatWidth(Type);
		if (!N || Size != N * int32(sizeof(float)) || (N > 1 && (Value.Type != EJson::Array || Value.AsArray().Num() != N))) { return false; }
		for (int32 I = 0; I < N; ++I)
		{
			const FJsonValue* Part = N == 1 ? &Value : Value.AsArray()[I].Get();
			double Number;
			if (!Part || Part->Type != EJson::Number || !Part->TryGetNumber(Number) || !FMath::IsFinite(Number) || FMath::Abs(Number) > MAX_flt) { return false; }
			const float Component = float(Number);
			FMemory::Memcpy(Memory + I * sizeof(float), &Component, sizeof(float));
		}
		return true;
	}

	static TSharedPtr<FJsonValue> Encode(const FType& Type, const FStructOnScope& Data)
	{
		const auto* Memory = Data.GetStructMemory();
		if (!Memory || Data.GetStruct() != Type.GetStruct() || !Type.GetScriptStruct()) { return nullptr; }
		if (Type == FType::GetBoolDef()) { return MakeShared<FJsonValueBoolean>(reinterpret_cast<const FNiagaraBool*>(Memory)->GetValue()); }
		if (Type.IsEnum() || Type == FType::GetIntDef())
		{
			int32 Integer;
			FMemory::Memcpy(&Integer, Memory, sizeof(Integer));
			if (Type.IsEnum()) { return MakeShared<FJsonValueString>(Type.GetEnum()->GetNameStringByValue(Integer)); }
			return MakeShared<FJsonValueNumber>(Integer);
		}
		const int32 N = FloatWidth(Type);
		if (!N || Type.GetStruct()->GetStructureSize() != N * int32(sizeof(float))) { return nullptr; }
		TArray<TSharedPtr<FJsonValue>> Values;
		for (int32 I = 0; I < N; ++I)
		{
			float Component;
			FMemory::Memcpy(&Component, Memory + I * sizeof(float), sizeof(float));
			if (!FMath::IsFinite(Component)) { return nullptr; }
			Values.Add(MakeShared<FJsonValueNumber>(Component));
		}
		if (N == 1) { return Values[0]; }
		return MakeShared<FJsonValueArray>(MoveTemp(Values));
	}


	static TArray<FNiagaraVariableBase> Available(FInput& Input)
	{
		TArray<FNiagaraVariableBase> Result;
		TSet<FInput::FNiagaraAvailableParameterInfo> Choices;
		FInput::FGetAvailableParameterArgs Args;
		Args.bIncludeConversionScripts = false;
		Input.GetAvailableParameters(Choices, Args);
		for (const auto& Choice : Choices)
		{
			if (!Choice.ConversionScript && Choice.Variable.GetType() == Input.GetInputType()) { Result.Add(Choice.Variable); }
		}
		return Result;
	}

	static bool Identity(const FJsonObject& Action, FGuid& Emitter, FGuid& Node)
	{
		return FGuid::ParseExact(Field(Action, TEXT("emitterId")), EGuidFormats::Digits, Emitter) && Emitter.IsValid()
			&& FGuid::ParseExact(Field(Action, TEXT("nodeGuid")), EGuidFormats::Digits, Node) && Node.IsValid();
	}

	bool Validate(const FJsonObject& Action, FString& Error)
	{
		FGuid Emitter, Node;
		const FString Input = Field(Action, TEXT("input"));
		if (Action.Values.Num() != 5 || Field(Action, TEXT("op")) != TEXT("SetModuleInput") || !Identity(Action, Emitter, Node)
			|| Input.IsEmpty() || Input.Len() > 1024)
		{
			return Fail(Error, TEXT("Expected SetModuleInput, emitterId, nodeGuid, input and one input change."));
		}
		if (Action.HasTypedField<EJson::Boolean>(TEXT("editCondition"))) { return true; }
		if (const auto Value = Action.TryGetField(TEXT("value")))
		{
			if (Value->Type == EJson::Boolean || (Value->Type == EJson::String && !Value->AsString().IsEmpty() && Value->AsString().Len() <= 256)) { return true; }
			auto Number = [](const FJsonValue* Part)
			{
				return Part && Part->Type == EJson::Number && FMath::IsFinite(Part->AsNumber()) && FMath::Abs(Part->AsNumber()) <= 1.e6;
			};
			if (Number(Value.Get())) { return true; }
			if (Value->Type != EJson::Array || Value->AsArray().Num() < 2 || Value->AsArray().Num() > 4)
			{
				return Fail(Error, TEXT("Expected bool, enum member name or 1..4 numeric components within +/-1e6."));
			}
			for (const auto& Part : Value->AsArray())
			{
				if (!Number(Part.Get())) { return Fail(Error, TEXT("Expected finite vector components within +/-1e6.")); }
			}
			return true;
		}
		const FString Attribute = Field(Action, TEXT("attribute"));
		if (!Attribute.IsEmpty() && Attribute.Len() <= 256) { return true; }
		const FString Script = Field(Action, TEXT("dynamicInput"));
		if ((Script.StartsWith(TEXT("/Game/")) || Script.StartsWith(TEXT("/Niagara/"))) && FPackageName::IsValidObjectPath(Script)
			&& !Script.Contains(TEXT(":"))) { return true; }
		const FString Expression = Field(Action, TEXT("expression"));
		if (Expression.IsEmpty() || Expression.Len() > 8192 || Expression.Contains(TEXT(";")) || Expression.Contains(TEXT("{"))
			|| Expression.Contains(TEXT("}")) || Expression.Contains(TEXT("//")) || Expression.Contains(TEXT("/*")))
		{
			return Fail(Error, TEXT("Provide a typed value, compatible attribute, editCondition, dynamicInput path, or single HLSL expression."));
		}
		return VisualEffectAutoFlowHlslRules::ValidateInserted(TEXT("OutValue = (") + Expression + TEXT(");"), {TEXT("OutValue")}, Error);
	}

	static bool Process(UNiagaraSystem& System, FInput& Input, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		if (Action.HasField(TEXT("editCondition")))
		{
			if (!Input.GetHasEditCondition() || !Action.HasTypedField<EJson::Boolean>(TEXT("editCondition")))
			{
				return Fail(Error, TEXT("Expected a boolean for an input with an edit condition."));
			}
			const bool bEnabled = Action.GetBoolField(TEXT("editCondition"));
			if (!bVerify) { Input.SetEditConditionEnabled(bEnabled); }
			return Input.GetEditConditionEnabled() == bEnabled || Fail(Error, TEXT("Edit condition readback mismatch."));
		}
		const FType Type = Input.GetInputType().RemoveStaticDef();
		if (const auto Value = Action.TryGetField(TEXT("value")))
		{
			if (!Type.GetScriptStruct()) { return Fail(Error, TEXT("Expected a numeric input.")); }
			auto Data = MakeShared<FStructOnScope>(Type.GetStruct());
			if (!Decode(Type, *Value, *Data)) { return Fail(Error, TEXT("Invalid local value for type ") + Type.GetName()); }
			if (!Type.IsEnum() && (Type == FType::GetIntDef() || Type == FType::GetFloatDef()))
			{
				const auto Limits = Input.GetInputWidgetCustomization();
				const double Number = Value->AsNumber();
				if ((Limits.bHasMinValue && Number < Limits.MinValue) || (Limits.bHasMaxValue && Number > Limits.MaxValue))
				{
					return Fail(Error, TEXT("Numeric input is outside the module's declared range."));
				}
			}
			if (!bVerify) { Input.SetLocalValue(Data); }
			const auto Read = Input.GetLocalValueStruct();
			if (Input.GetValueMode() != FMode::Local || !Read || Read->GetStruct() != Data->GetStruct() || !Read->GetStructMemory())
			{
				return Fail(Error, TEXT("Local input was not accepted."));
			}
			if (const int32 N = FloatWidth(Type))
			{
				float Expected[4], Actual[4];
				FMemory::Memcpy(Expected, Data->GetStructMemory(), N * sizeof(float));
				FMemory::Memcpy(Actual, Read->GetStructMemory(), N * sizeof(float));
				for (int32 I = 0; I < N; ++I)
				{
					if (!FMath::IsNearlyEqual(Expected[I], Actual[I], 1.e-6f)) { return Fail(Error, TEXT("Numeric input readback mismatch.")); }
				}
				return true;
			}
			return FMemory::Memcmp(Read->GetStructMemory(), Data->GetStructMemory(), Type.GetStruct()->GetStructureSize()) == 0
				|| Fail(Error, TEXT("Local input readback mismatch."));
		}
		if (Input.IsStaticParameter() || Input.GetInputType().IsStatic()) { return Fail(Error, TEXT("Static switches require local values.")); }
		if (Action.HasField(TEXT("attribute")))
		{
			const FString Attribute = Field(Action, TEXT("attribute"));
			for (const auto& Choice : Available(Input))
			{
				if (Choice.GetName().ToString().Equals(Attribute, ESearchCase::CaseSensitive))
				{
					if (!bVerify) { Input.SetLinkedParameterValue(Choice); }
					return (Input.GetValueMode() == FMode::Linked && Input.GetLinkedParameterValue() == Choice)
						|| Fail(Error, TEXT("Linked input readback mismatch."));
				}
			}
			return Fail(Error, TEXT("No compatible parameter at this stack location: ") + Attribute);
		}
		if (Action.HasField(TEXT("dynamicInput")))
		{
			// The patch guard pins this external script alongside existing dependencies.
			const FString Path = Field(Action, TEXT("dynamicInput"));
			auto* Script = LoadObject<UNiagaraScript>(nullptr, *Path);
			if (!Script || !Script->IsAsset() || Script->GetUsage() != ENiagaraScriptUsage::DynamicInput
				|| !Script->GetPathName().Equals(Path, ESearchCase::CaseSensitive) || !Script->GetLatestScriptData())
			{
				return Fail(Error, TEXT("Expected a saved Niagara dynamic input asset at ") + Path);
			}
			const auto Version = Script->IsVersioningEnabled() ? Script->GetExposedVersion().VersionGuid : FGuid();
			auto* Source = Cast<UNiagaraScriptSource>(Script->GetSource(Version));
			TArray<UNiagaraNodeOutput*> Outputs;
			if (Source && Source->NodeGraph) { Source->NodeGraph->GetNodesOfClass(Outputs); }
			if (Outputs.Num() != 1 || Outputs[0]->GetOutputs().Num() != 1 || Outputs[0]->GetOutputs()[0].GetType() != Input.GetInputType())
			{
				return Fail(Error, TEXT("Missing dynamic input or output type mismatch."));
			}
			if (!bVerify) { Input.SetDynamicInput(Script, FString(), Version); }
			auto* Node = Input.GetDynamicInputNode();
			return (Input.GetValueMode() == FMode::Dynamic && Node && Node->FunctionScript == Script && Node->IsIn(&System)
				&& Node->SelectedScriptVersion == Version) || Fail(Error, TEXT("Dynamic input readback failed."));
		}
		const FString Expression = Field(Action, TEXT("expression"));
		if (!Input.SupportsCustomExpressions() || Type.IsEnum()) { return Fail(Error, TEXT("Input does not support numeric expressions.")); }
		if (!bVerify) { Input.SetCustomExpression(Expression); }
		return (Input.GetValueMode() == FMode::Expression && Input.GetCustomExpressionText().ToString().Equals(Expression, ESearchCase::CaseSensitive))
			|| Fail(Error, TEXT("Expression readback mismatch."));
	}

	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		FContext Context;
		FGuid Emitter, Node;
		if (!Validate(Action, Error) || !Identity(Action, Emitter, Node)) { return false; }
		if (!Context.Initialize(System)) { return Fail(Error, TEXT("Expected private System scripts.")); }
		const FString Path = Field(Action, TEXT("input"));
		FInput* Target = nullptr;
		for (const auto& Entry : Context.Entries)
		{
			if (Entry.EmitterId != Emitter || Entry.Item->GetModuleNode().NodeGuid != Node) { continue; }
			for (auto* Input : Inputs(*Entry.Item))
			{
				if (!PathFor(*Input).Equals(Path, ESearchCase::CaseSensitive)) { continue; }
				if (Target && Target != Input) { return Fail(Error, TEXT("Ambiguous module input.")); }
				Target = Input;
			}
		}
		if (!Target) { return Fail(Error, TEXT("Input not found. Check module identity, switches and nested path: ") + Path); }
		return Process(System, *Target, Action, bVerify, Error);
	}

	static TSharedRef<FJsonObject> DescribeInput(FInput& Input)
	{
		const FType Type = Input.GetInputType().RemoveStaticDef();
		auto Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("input"), PathFor(Input));
		Row->SetStringField(TEXT("type"), Type.GetName());
		Row->SetBoolField(TEXT("static"), Input.IsStaticParameter());
		Row->SetBoolField(TEXT("visible"), Input.GetShouldPassFilterForVisibleCondition());
		if (!Input.IsStaticParameter() && !Input.GetInputType().IsStatic())
		{
			TArray<FString> Names;
			for (const auto& Choice : Available(Input)) { Names.Add(Choice.GetName().ToString()); }
			Names.Sort();
			TArray<TSharedPtr<FJsonValue>> Links;
			for (const auto& Name : Names) { Links.Add(MakeShared<FJsonValueString>(Name)); }
			Row->SetArrayField(TEXT("links"), MoveTemp(Links));
		}
		if (Input.GetHasEditCondition()) { Row->SetBoolField(TEXT("editCondition"), Input.GetEditConditionEnabled()); }
		if (const auto* Enum = Type.GetEnum())
		{
			TArray<TSharedPtr<FJsonValue>> Members;
			for (int32 I = 0; I < Enum->NumEnums(); ++I)
			{
				const FString Key = Enum->GetNameStringByIndex(I);
				if (!Enum->HasMetaData(TEXT("Hidden"), I) && !Key.EndsWith(TEXT("_MAX"))) { Members.Add(MakeShared<FJsonValueString>(Key)); }
			}
			Row->SetArrayField(TEXT("enum"), MoveTemp(Members));
		}
		const auto Mode = Input.GetValueMode();
		if (Mode == FMode::Local)
		{
			if (auto Local = Input.GetLocalValueStruct())
			{
				if (auto Value = Encode(Type, *Local)) { Row->SetField(TEXT("value"), Value); }
			}
		}
		else if (Mode == FMode::Linked || Mode == FMode::LinkedShared)
		{
			Row->SetStringField(TEXT("attribute"), Input.GetLinkedParameterValue().GetName().ToString());
		}
		else if (Mode == FMode::Dynamic)
		{
			auto* Dynamic = Input.GetDynamicInputNode();
			if (Dynamic && Dynamic->FunctionScript) { Row->SetStringField(TEXT("dynamicInput"), Dynamic->FunctionScript->GetPathName()); }
		}
		else if (Mode == FMode::Expression) { Row->SetStringField(TEXT("expression"), Input.GetCustomExpressionText().ToString()); }
		return Row;
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System)
	{
		FContext Context;
		auto Result = MakeShared<FJsonObject>();
		if (!Context.Initialize(System))
		{
			Result->SetStringField(TEXT("error"), TEXT("System contains non-local scripts."));
			return Result;
		}
		TArray<TSharedPtr<FJsonValue>> Modules;
		for (const auto& Entry : Context.Entries)
		{
			auto& Node = Entry.Item->GetModuleNode();
			auto* Output = Entry.Item->GetOutputNode();
			auto Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("emitterId"), Entry.EmitterId.ToString(EGuidFormats::Digits));
			Row->SetStringField(TEXT("nodeGuid"), Node.NodeGuid.ToString(EGuidFormats::Digits));
			Row->SetStringField(TEXT("module"), Node.GetFunctionName());
			Row->SetStringField(TEXT("usage"), StaticEnum<ENiagaraScriptUsage>()->GetNameStringByValue(int64(Output->GetUsage())));
			Row->SetStringField(TEXT("usageId"), Output->GetUsageId().ToString(EGuidFormats::Digits));
			TArray<TSharedPtr<FJsonValue>> Parameters;
			for (auto* Input : Inputs(*Entry.Item)) { Parameters.Add(MakeShared<FJsonValueObject>(DescribeInput(*Input))); }
			Row->SetArrayField(TEXT("inputs"), MoveTemp(Parameters));
			Modules.Add(MakeShared<FJsonValueObject>(Row));
		}
		Result->SetArrayField(TEXT("modules"), MoveTemp(Modules));
		return Result;
	}
}
