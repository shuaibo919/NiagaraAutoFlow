#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class FJsonValue;
class UNiagaraSystem;

namespace VisualEffectAutoFlowGraph
{
	using FActions = TArray<TSharedPtr<FJsonValue>>;
	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System, bool bPreview);
	bool Validate(const FActions& Actions, FString& Error);
	FString Key(const FActions& Actions);
	FString MaterialBindings(UNiagaraSystem& System);
	bool CheckBindings(UNiagaraSystem& System, const FJsonObject& Operation, FString& Error);
	bool Apply(UNiagaraSystem& System, const FJsonObject& Operation, FJsonObject& Receipt, FString& Error);
	bool Verify(UNiagaraSystem& System, const FJsonObject& Operation, FString& Error);
}
