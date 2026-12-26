#include "VisualEffectAutoFlowGraph.h"

#include "Dom/JsonObject.h"
#include "Materials/MaterialInterface.h"
#include "VisualEffectAutoFlowHlslRules.h"
#include "VisualEffectAutoFlowOptimizeInputs.h"
#include "VisualEffectAutoFlowOptimizeProperties.h"
#include "VisualEffectAutoFlowOptimizeStages.h"
#include "VisualEffectAutoFlowParticleModule.h"
#include "VisualEffectAutoFlowRendererGraph.h"
#include "VisualEffectAutoFlowReports.h"
#include "VisualEffectAutoFlowStackGraph.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraSystem.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

namespace VisualEffectAutoFlowGraph
{
	static constexpr int32 MaxActions = 64;

	static bool Fail(FString& Error, const FString& Message)
	{
		Error = Message;
		return false;
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System, bool bPreview)
	{
		auto Graph = MakeShared<FJsonObject>();
		Graph->SetStringField(TEXT("targetId"), TEXT("NiagaraGraph"));
		Graph->SetBoolField(TEXT("previewAllowed"), bPreview);
		Graph->SetNumberField(TEXT("maxActions"), MaxActions);
		Graph->SetStringField(TEXT("scope"), TEXT("Optimize existing System only. Use observed 32-digit IDs. OptimizeSystem omits emitterId. Keep original materials."));
		VisualEffectAutoFlowParticleModule::Describe(System, *Graph);
		Graph->SetObjectField(TEXT("stack"), VisualEffectAutoFlowStackGraph::Describe(System));
		Graph->SetObjectField(TEXT("renderer"), VisualEffectAutoFlowRendererGraph::Describe(System));
		Graph->SetObjectField(TEXT("moduleInputs"), VisualEffectAutoFlowOptimizeInputs::Describe(System));
		Graph->SetObjectField(TEXT("tuning"), VisualEffectAutoFlowOptimizeProperties::Describe(System));
		Graph->SetObjectField(TEXT("stageTuning"), VisualEffectAutoFlowOptimizeStages::Describe(System));
		return Graph;
	}

	static bool GuidField(const FJsonObject& Action, const TCHAR* KeyName, FString& Text)
	{
		FGuid Value;
		return Action.TryGetStringField(KeyName, Text) && Text.Len() == 32
			&& FGuid::ParseExact(Text, EGuidFormats::Digits, Value) && Value.IsValid();
	}

	static bool IsRenderer(const FString& Op)
	{
		return Op == TEXT("SetRenderer") || Op == TEXT("BindAttribute");
	}

	bool Validate(const FActions& Actions, FString& Error)
	{
		if (Actions.IsEmpty() || Actions.Num() > MaxActions) { return Fail(Error, TEXT("Provide 1..64 graph actions.")); }
		TSet<FString> Writes;
		for (const auto& Item : Actions)
		{
			const TSharedPtr<FJsonObject>* Value = nullptr;
			FString Op, Id;
			if (!Item || !Item->TryGetObject(Value) || !(**Value).TryGetStringField(TEXT("op"), Op)
				|| (Op != TEXT("OptimizeSystem") && !GuidField(**Value, TEXT("emitterId"), Id)))
			{
				return Fail(Error, TEXT("Expected graph action op and 32-digit emitterId."));
			}
			const auto& Action = **Value;
			FString Target;
			if (Op == TEXT("OptimizeSystem") || Op == TEXT("OptimizeEmitter") || Op == TEXT("OptimizeRenderer"))
			{
				if (!VisualEffectAutoFlowOptimizeProperties::Validate(Action, Error)) { return false; }
				const FString Property = Action.GetStringField(TEXT("property"));
				if (Op == TEXT("OptimizeRenderer"))
				{
					Target = Id + TEXT("/") + FString::FromInt(int32(Action.GetNumberField(TEXT("rendererIndex")))) + TEXT("/") + Property;
				}
				else { Target = Op + TEXT("/") + Id + TEXT("/") + Property; }
			}
			else if (Op == TEXT("OptimizeStage"))
			{
				if (!VisualEffectAutoFlowOptimizeStages::Validate(Action, Error)) { return false; }
				Target = Id + TEXT("/stage/") + Action.GetStringField(TEXT("usageId")) + TEXT("/") + Action.GetStringField(TEXT("property"));
			}
			else if (Op == TEXT("SetModuleInput"))
			{
				if (!VisualEffectAutoFlowOptimizeInputs::Validate(Action, Error)) { return false; }
				Target = Id + TEXT("/") + Action.GetStringField(TEXT("nodeGuid")) + TEXT("/") + Action.GetStringField(TEXT("input"));
				if (Action.HasField(TEXT("editCondition"))) { Target += TEXT("/editCondition"); }
			}
			else if (IsRenderer(Op))
			{
				double Index;
				const bool bBind = Op == TEXT("BindAttribute");
				if (!Action.TryGetNumberField(TEXT("rendererIndex"), Index) || !FMath::IsFinite(Index)
					|| Index < 0 || Index > MAX_int32 || Index != int32(Index) || Action.Values.Num() != 5
					|| !Action.TryGetStringField(bBind ? TEXT("binding") : TEXT("property"), Target)
					|| !Action.HasField(bBind ? TEXT("attribute") : TEXT("value")))
				{
					return Fail(Error, TEXT("Invalid renderer index, property or binding."));
				}
				Target = Id + TEXT("/") + FString::FromInt(int32(Index)) + TEXT("/") + Target;
			}
			else if (Op == TEXT("RewriteScratch"))
			{
				FString Body;
				if (Action.Values.Num() != 4 || !Action.TryGetStringField(TEXT("name"), Target)
					|| Target.IsEmpty() || Target.Len() > 128 || !Action.TryGetStringField(TEXT("hlsl"), Body)
					|| Body.IsEmpty() || Body.Len() > 32768) { return Fail(Error, TEXT("Invalid RewriteScratch.")); }
				Target = TEXT("module/") + Target;
			}
			else if (Op == TEXT("InsertModule"))
			{
				if (!VisualEffectAutoFlowParticleModule::Validate(Action, Error)) { return false; }
				Target = TEXT("module/AF_") + Action.GetStringField(TEXT("name"));
			}
			else
			{
				FString Node;
				if (!GuidField(Action, TEXT("nodeGuid"), Node)) { return Fail(Error, TEXT("Expected a 32-digit module nodeGuid.")); }
				Target = Id + TEXT("/") + Node + TEXT("/");
				if (Op == TEXT("SetInput") || Op == TEXT("LinkInput"))
				{
					FString Input;
					if (Action.Values.Num() != 5 || !Action.TryGetStringField(TEXT("input"), Input)
						|| !Action.HasField(Op == TEXT("SetInput") ? TEXT("value") : TEXT("attribute")))
					{
						return Fail(Error, TEXT("Missing module input or value."));
					}
					Target += Input;
				}
				else if (Action.Values.Num() == 4 && ((Op == TEXT("SetModuleEnabled") && Action.HasTypedField<EJson::Boolean>(TEXT("enabled")))
					|| (Op == TEXT("MoveModule") && Action.HasTypedField<EJson::String>(TEXT("beforeGuid")))))
				{
					Target += Op;
				}
				else { return Fail(Error, TEXT("Unsupported or malformed graph action: ") + Op); }
			}
			Target.ToLowerInline();
			if (Writes.Contains(Target)) { return Fail(Error, TEXT("Repeated graph destination: ") + Target); }
			Writes.Add(MoveTemp(Target));
		}
		return true;
	}

	FString Key(const FActions& Actions)
	{
		FActions Normalized;
		for (const auto& Item : Actions)
		{
			auto Copy = MakeShared<FJsonObject>();
			Copy->Values = Item->AsObject()->Values;
			FString Body, Tokens, Error;
			if (Copy->TryGetStringField(TEXT("hlsl"), Body) && VisualEffectAutoFlowHlslRules::TokenKey(Body, Tokens, Error))
			{
				Copy->SetStringField(TEXT("hlsl"), Tokens);
			}
			Normalized.Add(MakeShared<FJsonValueObject>(Copy));
		}
		FString Text;
		FJsonSerializer::Serialize(Normalized, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
		return Text;
	}

	// Track all renderer slots independently of the experimental material grant.
	FString MaterialBindings(UNiagaraSystem& System)
	{
		FString Slots;
		for (const auto& Handle : System.GetEmitterHandles())
		{
			const auto* Data = Handle.GetEmitterData();
			if (!Data) { continue; }
			Slots += Handle.GetId().ToString();
			for (auto* Renderer : Data->GetRenderers())
			{
				Slots += TEXT("|");
				if (!Renderer) { continue; }
				TArray<UMaterialInterface*> Materials;
				Renderer->GetUsedMaterials(nullptr, Materials);
				for (const auto* Material : Materials)
				{
					Slots += (Material ? Material->GetPathName(&System) : FString(TEXT("None"))) + TEXT(";");
				}
			}
		}
		return FGuid::NewDeterministicGuid(Slots).ToString();
	}

	bool CheckBindings(UNiagaraSystem& System, const FJsonObject& Operation, FString& Error)
	{
		return Operation.GetObjectField(TEXT("expect"))->GetStringField(TEXT("materialBindings")) == MaterialBindings(System)
			|| Fail(Error, TEXT("Renderer material bindings changed. Rejecting graph operation."));
	}

	static bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		const FString Op = Action.GetStringField(TEXT("op"));
		if (Op == TEXT("OptimizeSystem") || Op == TEXT("OptimizeEmitter") || Op == TEXT("OptimizeRenderer"))
		{
			return VisualEffectAutoFlowOptimizeProperties::Execute(System, Action, bVerify, Error);
		}
		if (Op == TEXT("OptimizeStage")) { return VisualEffectAutoFlowOptimizeStages::Execute(System, Action, bVerify, Error); }
		if (Op == TEXT("SetModuleInput")) { return VisualEffectAutoFlowOptimizeInputs::Execute(System, Action, bVerify, Error); }
		if (IsRenderer(Op))
		{
			return bVerify ? VisualEffectAutoFlowRendererGraph::Verify(System, Action, Error) : VisualEffectAutoFlowRendererGraph::Apply(System, Action, Error);
		}
		if (Op == TEXT("InsertModule") || Op == TEXT("RewriteScratch"))
		{
			return VisualEffectAutoFlowParticleModule::Execute(System, Action, bVerify, Error);
		}
		return bVerify ? VisualEffectAutoFlowStackGraph::Verify(System, Action, Error) : VisualEffectAutoFlowStackGraph::Apply(System, Action, Error);
	}

	bool Apply(UNiagaraSystem& System, const FJsonObject& Operation, FJsonObject& Receipt, FString& Error)
	{
		const auto& Actions = Operation.GetArrayField(TEXT("niagaraGraph"));
		if (!Validate(Actions, Error) || !CheckBindings(System, Operation, Error)) { return false; }
		// Permit new private intermediate attributes, but never let a typo silently read
		// a zero default. A new attribute must be produced first in the same emitter.
		TMap<FString, FString> Produced;
		TSharedPtr<FJsonObject> InitialLayout;
		for (const auto& Item : Actions)
		{
			const auto Module = Item->AsObject();
			if (Module->GetStringField(TEXT("op")) != TEXT("InsertModule")) { continue; }
			const FString EmitterId = Module->GetStringField(TEXT("emitterId"));
			for (const auto* Direction : { TEXT("inputs"), TEXT("outputs") })
			{
				for (const auto& Pin : Module->GetArrayField(Direction))
				{
					const FString Attribute = Pin->AsObject()->GetStringField(TEXT("attribute"));
					if (!Attribute.StartsWith(TEXT("Particles.AF_"), ESearchCase::CaseSensitive)) { continue; }
					const FString Type = Pin->AsObject()->GetStringField(TEXT("type"));
					const FString Key = EmitterId + TEXT("/") + Attribute;
					if (const FString* Known = Produced.Find(Key))
					{
						if (*Known != Type) { return Fail(Error, TEXT("Conflicting intermediate attribute type: ") + Attribute); }
					}
					else if (FCString::Strcmp(Direction, TEXT("inputs")) == 0)
					{
						if (!InitialLayout)
						{
							auto Description = MakeShared<FJsonObject>();
							VisualEffectAutoFlowParticleModule::Describe(System, *Description);
							InitialLayout = Description->GetObjectField(TEXT("attributes"));
						}
						const TSharedPtr<FJsonObject>* Layout = nullptr;
						FString Existing;
						if (!InitialLayout->TryGetObjectField(EmitterId, Layout) || !(*Layout)->TryGetStringField(Attribute, Existing) || Existing != Type)
						{
							return Fail(Error, TEXT("No earlier producer for ") + Attribute);
						}
					}
					Produced.Add(Key, Type);
				}
			}
		}
		System.Modify();
		FActions Results;
		for (const auto& Item : Actions)
		{
			const auto& Action = *Item->AsObject();
			if (!Execute(System, Action, false, Error))
			{
				Error = FString::Printf(TEXT("Graph action %d (%s): %s"), Results.Num() + 1, *Action.GetStringField(TEXT("op")), *Error);
				return false;
			}
			auto Result = MakeShared<FJsonObject>();
			Result->SetNumberField(TEXT("index"), Results.Num());
			Result->SetStringField(TEXT("op"), Action.GetStringField(TEXT("op")));
			for (const TCHAR* Field : {TEXT("emitterId"), TEXT("nodeGuid"), TEXT("usageId"), TEXT("property"), TEXT("input")})
			{
				FString Address;
				if (Action.TryGetStringField(Field, Address)) { Result->SetStringField(Field, Address); }
			}
			Results.Add(MakeShared<FJsonValueObject>(Result));
			// Drain editor-initiated requests before another stack editor opens. Compile the
			// whole algorithm after all actions so intermediate graphs need not be viable.
			if (System.HasActiveCompilations() || System.HasOutstandingCompilationRequests(true))
			{
				VisualEffectAutoFlowReports::FinishCompilation(System);
			}
		}
		Receipt.SetArrayField(TEXT("graphResults"), MoveTemp(Results));
		return CheckBindings(System, Operation, Error);
	}

	bool Verify(UNiagaraSystem& System, const FJsonObject& Operation, FString& Error)
	{
		const auto& Actions = Operation.GetArrayField(TEXT("niagaraGraph"));
		if (!Validate(Actions, Error) || !CheckBindings(System, Operation, Error)) { return false; }
		for (int32 I = 0; I < Actions.Num(); ++I)
		{
			if (!Execute(System, *Actions[I]->AsObject(), true, Error))
			{
				Error = FString::Printf(TEXT("Graph readback %d: %s"), I + 1, *Error);
				return false;
			}
		}
		return true;
	}
}
