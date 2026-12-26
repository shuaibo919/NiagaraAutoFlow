#include "VisualEffectAutoFlowOptimizeStages.h"

#include "Dom/JsonObject.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSimulationStageBase.h"
#include "NiagaraSystem.h"
#include "UObject/UnrealType.h"

namespace VisualEffectAutoFlowOptimizeStages
{
	static bool Fail(FString& Error, const FString& Message)
	{
		Error = Message;
		return false;
	}

	static bool ReadId(const FJsonObject& Action, const TCHAR* Field, FGuid& Out)
	{
		FString Text;
		return Action.TryGetStringField(Field, Text) && Text.Len() == 32
			&& FGuid::ParseExact(Text, EGuidFormats::Digits, Out) && Out.IsValid();
	}

	bool Validate(const FJsonObject& Action, FString& Error)
	{
		FString Op, Key;
		FGuid Id;
		if (Action.Values.Num() != 5 || !Action.TryGetStringField(TEXT("op"), Op) || Op != TEXT("OptimizeStage")
			|| !ReadId(Action, TEXT("emitterId"), Id) || !ReadId(Action, TEXT("usageId"), Id)
			|| !Action.TryGetStringField(TEXT("property"), Key))
		{
			return Fail(Error, TEXT("OptimizeStage expects emitterId, usageId, property and value."));
		}
		if (Key == TEXT("enabled") || Key == TEXT("disablePartialParticleUpdate") || Key == TEXT("updateAttributeInitialValues"))
		{
			return Action.HasTypedField<EJson::Boolean>(TEXT("value")) || Fail(Error, TEXT("Expected a boolean stage option."));
		}
		if (Key != TEXT("numIterations") && Key != TEXT("spawnNumber") && Key != TEXT("minSpawnNumber") && Key != TEXT("maxEventsPerFrame"))
		{
			return Fail(Error, TEXT("Unsupported stage property: ") + Key);
		}
		double Value;
		const int32 Minimum = Key == TEXT("numIterations") ? 1 : 0;
		if (!Action.HasTypedField<EJson::Number>(TEXT("value")) || !Action.TryGetNumberField(TEXT("value"), Value)
			|| !FMath::IsFinite(Value) || Value < Minimum || Value > MAX_int32 || Value != int32(Value))
		{
			return Fail(Error, TEXT("Expected a nonnegative integer count, with at least one iteration."));
		}
		return true;
	}

	struct FTarget
	{
		UNiagaraSimulationStageBase* Stage = nullptr;
		const FNiagaraEventScriptProperties* Event = nullptr;

		UNiagaraScript* Script() const { return Stage ? Stage->Script.Get() : Event->Script.Get(); }

		// Use the same local, unbound properties for discovery, execution and disk readback.
		TSharedRef<FJsonObject> Properties() const
		{
			auto Props = MakeShared<FJsonObject>();
			if (Stage)
			{
				Props->SetBoolField(TEXT("enabled"), Stage->bEnabled);
				if (const auto* Generic = Cast<UNiagaraSimulationStageGeneric>(Stage))
				{
					const auto& Count = Generic->NumIterations;
					if (Count.ResolvedParameter.GetName().IsNone() && Count.AliasedParameter.GetName().IsNone()
						&& Count.ResolvedParameter.GetType() == FNiagaraTypeDefinition::GetIntDef()
						&& Count.GetDefaultValueArray().Num() == sizeof(int32))
					{
						Props->SetNumberField(TEXT("numIterations"), Count.GetDefaultValue<int32>());
					}
					if (Generic->IterationSource == ENiagaraIterationSource::Particles)
					{
						Props->SetBoolField(TEXT("disablePartialParticleUpdate"), Generic->bDisablePartialParticleUpdate);
					}
				}
			}
			else
			{
				Props->SetNumberField(TEXT("maxEventsPerFrame"), Event->MaxEventsPerFrame);
				if (Event->ExecutionMode == EScriptExecutionMode::SpawnedParticles)
				{
					Props->SetNumberField(TEXT("spawnNumber"), Event->SpawnNumber);
					Props->SetBoolField(TEXT("updateAttributeInitialValues"), Event->UpdateAttributeInitialValues);
					if (Event->bRandomSpawnNumber) { Props->SetNumberField(TEXT("minSpawnNumber"), Event->MinSpawnNumber); }
				}
			}
			return Props;
		}
	};

	static TArray<FTarget> Targets(const FNiagaraEmitterHandle& Handle, UNiagaraSystem& System)
	{
		TArray<FTarget> Result;
		const auto* Data = Handle.GetEmitterData();
		if (!Data || !Handle.GetIsEnabled()) { return Result; }
		UNiagaraEmitter* Emitter = Handle.GetInstance().Emitter;
		if (!Emitter || !Emitter->IsIn(&System)) { return Result; }
		if (Data->SimTarget == ENiagaraSimTarget::GPUComputeSim)
		{
			for (auto* Stage : Data->GetSimulationStages())
			{
				if (Stage && Stage->IsIn(Emitter) && Stage->Script && Stage->Script->IsIn(Emitter)
					&& Stage->Script->GetUsageId().IsValid() && Stage->Script->GetUsage() == ENiagaraScriptUsage::ParticleSimulationStageScript)
				{
					Result.Add(FTarget{Stage, nullptr});
				}
			}
		}
		else
		{
			for (const auto& Event : Data->GetEventHandlers())
			{
				// GetEventHandlerByIdUnsafe traverses the entire array and assumes non-null scripts.
				if (!Event.Script) { return {}; }
				if (Event.Script->IsIn(Emitter) && Event.Script->GetUsageId().IsValid()
					&& Event.Script->GetUsage() == ENiagaraScriptUsage::ParticleEventScript)
				{
					Result.Add(FTarget{nullptr, &Event});
				}
			}
		}
		return Result;
	}

	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System)
	{
		auto Result = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Stages, Events;
		for (const auto& Handle : System.GetEmitterHandles())
		{
			for (const auto& Target : Targets(Handle, System))
			{
				auto Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("emitter"), Handle.GetName().ToString());
				Row->SetStringField(TEXT("emitterId"), Handle.GetId().ToString(EGuidFormats::Digits));
				Row->SetStringField(TEXT("usageId"), Target.Script()->GetUsageId().ToString(EGuidFormats::Digits));
				Row->SetObjectField(TEXT("properties"), Target.Properties());
				if (Target.Stage)
				{
					Row->SetStringField(TEXT("name"), Target.Stage->SimulationStageName.ToString());
					if (const auto* Generic = Cast<UNiagaraSimulationStageGeneric>(Target.Stage))
					{
						Row->SetStringField(TEXT("iterationSource"), StaticEnum<ENiagaraIterationSource>()->GetNameStringByValue(int64(Generic->IterationSource)));
						Row->SetStringField(TEXT("iterationBinding"), Generic->NumIterations.ResolvedParameter.GetName().ToString());
					}
					Stages.Add(MakeShared<FJsonValueObject>(Row));
				}
				else
				{
					Row->SetStringField(TEXT("name"), Target.Event->SourceEventName.ToString());
					Row->SetStringField(TEXT("executionMode"), StaticEnum<EScriptExecutionMode>()->GetNameStringByValue(int64(Target.Event->ExecutionMode)));
					Events.Add(MakeShared<FJsonValueObject>(Row));
				}
			}
		}
		Result->SetArrayField(TEXT("stages"), MoveTemp(Stages));
		Result->SetArrayField(TEXT("events"), MoveTemp(Events));
		return Result;
	}

	static void SetStage(UNiagaraSimulationStageBase& Stage, const FJsonObject& Action, const FString& Key)
	{
		Stage.Modify();
		if (Key == TEXT("enabled"))
		{
			Stage.SetEnabled(Action.GetBoolField(TEXT("value")));
			return;
		}
		auto* Generic = CastChecked<UNiagaraSimulationStageGeneric>(&Stage);
		const bool bIterations = Key == TEXT("numIterations");
		FProperty* Prop = FindFProperty<FProperty>(Generic->GetClass(), bIterations
			? GET_MEMBER_NAME_CHECKED(UNiagaraSimulationStageGeneric, NumIterations)
			: GET_MEMBER_NAME_CHECKED(UNiagaraSimulationStageGeneric, bDisablePartialParticleUpdate));
		Generic->PreEditChange(Prop);
		if (bIterations)
		{
			const int32 Count = int32(Action.GetNumberField(TEXT("value")));
			Generic->NumIterations.SetDefaultValueEditorOnly(Count);
		}
		else { Generic->bDisablePartialParticleUpdate = Action.GetBoolField(TEXT("value")); }
		FPropertyChangedEvent Changed(Prop, EPropertyChangeType::ValueSet);
		Generic->PostEditChangeProperty(Changed);
	}

	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error)
	{
		if (!Validate(Action, Error)) { return false; }
		FGuid EmitterId, UsageId;
		ReadId(Action, TEXT("emitterId"), EmitterId);
		ReadId(Action, TEXT("usageId"), UsageId);
		const auto* Handle = System.GetEmitterHandles().FindByPredicate(
			[&](const FNiagaraEmitterHandle& Item) { return Item.GetId() == EmitterId; });
		if (!Handle) { return Fail(Error, TEXT("Stage emitter not found.")); }

		const auto Matches = Targets(*Handle, System).FilterByPredicate(
			[&](const FTarget& Target) { return Target.Script()->GetUsageId() == UsageId; });
		if (Matches.Num() != 1) { return Fail(Error, TEXT("Expected one locally owned active stage or event handler.")); }
		const auto& Target = Matches[0];
		const auto Props = Target.Properties();
		const FString Key = Action.GetStringField(TEXT("property"));
		if (!Props->HasField(Key)) { return Fail(Error, TEXT("Cannot edit a bound or unavailable property: ") + Key); }
		const bool bBool = Props->HasTypedField<EJson::Boolean>(Key);
		const bool bMatches = bBool ? Props->GetBoolField(Key) == Action.GetBoolField(TEXT("value"))
			: Props->GetNumberField(Key) == Action.GetNumberField(TEXT("value"));
		if (bVerify) { return bMatches || Fail(Error, TEXT("Stage property readback failed: ") + Key); }
		if (bMatches) { return Fail(Error, TEXT("Stage already has the requested value.")); }

		UNiagaraEmitter* Emitter = Handle->GetInstance().Emitter;
		Emitter->Modify();
		if (Target.Stage)
		{
			SetStage(*Target.Stage, Action, Key);
		}
		else
		{
			auto* Event = Handle->GetEmitterData()->GetEventHandlerByIdUnsafe(UsageId);
			if (!Event || Event != Target.Event) { return Fail(Error, TEXT("Event handler changed during edit.")); }
			const uint32 Count = bBool ? 0u : uint32(Action.GetNumberField(TEXT("value")));
			if (Event->bRandomSpawnNumber && ((Key == TEXT("minSpawnNumber") && Count > Event->SpawnNumber)
				|| (Key == TEXT("spawnNumber") && Count < Event->MinSpawnNumber)))
			{
				return Fail(Error, TEXT("Random spawns require minSpawnNumber <= spawnNumber."));
			}
			if (Key == TEXT("maxEventsPerFrame")) { Event->MaxEventsPerFrame = Count; }
			else if (Key == TEXT("spawnNumber")) { Event->SpawnNumber = Count; }
			else if (Key == TEXT("minSpawnNumber")) { Event->MinSpawnNumber = Count; }
			else { Event->UpdateAttributeInitialValues = Action.GetBoolField(TEXT("value")); }
			Emitter->PostEditChange();
		}
		// Resolve again after editor callbacks. Never hold a writable event pointer across a recompile.
		return Execute(System, Action, true, Error);
	}
}
