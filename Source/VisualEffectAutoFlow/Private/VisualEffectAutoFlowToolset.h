#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "UObject/Class.h"

#include "VisualEffectAutoFlowToolset.generated.h"

class UNiagaraScript;
class UNiagaraSystem;
struct FNiagaraEmitterHandle;
struct FNiagaraPlatformSet;
struct FVersionedNiagaraEmitterData;

/** A compiled script addressed as (EmitterName, ScriptUsage, UsageIndex); EmitterName is empty for system scripts. */
struct FVisualEffectAutoFlowScriptSlot
{
	const UNiagaraScript* Script = nullptr;
	FString EmitterName;
	FString ScriptUsage;

	/** Distinguishes repeated usages, e.g. several event handlers. */
	int32 UsageIndex = 0;
};

/** Single-assignment result shared by the commandlet and interactive editor. Poll on the game thread. */
UCLASS(Abstract, BlueprintType)
class UVisualEffectAutoFlowAsyncResult : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	bool bIsComplete = false;

	UPROPERTY(BlueprintReadOnly, Category = "VisualEffectAutoFlow")
	FString Error;

	bool SetError(const FString& Message)
	{
		if (bIsComplete) { return false; }
		Error = Message.IsEmpty() ? TEXT("AutoFlow operation failed.") : Message;
		bIsComplete = true;
		return true;
	}

protected:
	template <typename T>
	bool Complete(const T& InValue, T& OutValue)
	{
		if (bIsComplete) { return false; }
		OutValue = InValue;
		bIsComplete = true;
		return true;
	}
};

/** Shared Niagara data access helpers. Keep the original class names for reflected callers. */
UCLASS(Abstract, BlueprintType, Hidden)
class UVisualEffectAutoFlowToolset : public UObject
{
	GENERATED_BODY()

public:
	static void Error(const FString& Message);

	static bool ValidateSystem(const UNiagaraSystem* System);

	/** Raises an error listing the available emitters and returns INDEX_NONE when not found. */
	static int32 FindEmitterIndex(const UNiagaraSystem& System, FName EmitterName);

	static const FNiagaraEmitterHandle* FindEmitterHandle(const UNiagaraSystem& System, FName EmitterName);

	/** Also requires a Standard (non-stateless) emitter. */
	static FVersionedNiagaraEmitterData* FindEmitterData(const UNiagaraSystem& System, FName EmitterName);

	static void GatherScriptSlots(const UNiagaraSystem& System, TArray<FVisualEffectAutoFlowScriptSlot>& OutSlots);

	static const FVisualEffectAutoFlowScriptSlot* FindScriptSlot(const TArray<FVisualEffectAutoFlowScriptSlot>& Slots, FName EmitterName, const FString& ScriptUsage, int32 UsageIndex);

	/** Data set variables carry no Particles. namespace while renderer bindings do. */
	static FString NormalizeAttributeName(const FString& Name);

	static TArray<FString> GetEmitterNames(const UNiagaraSystem& System);

	static int32 GetNumQualityLevels();

	/** Evaluates the effect quality mask only; device-profile and CVar conditions are ignored. */
	static TArray<int32> GetEnabledQualityLevels(const FNiagaraPlatformSet& Platforms);

	template<typename TEnum>
	static FString EnumToString(TEnum Value)
	{
		return StaticEnum<TEnum>()->GetNameStringByValue(static_cast<int64>(Value));
	}
};
