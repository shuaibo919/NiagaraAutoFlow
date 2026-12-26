#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

// Numeric optimizer actions use the same private stack identity as SetInput. No asset editing.
namespace VisualEffectAutoFlowOptimizeInputs
{
	bool Validate(const FJsonObject& Action, FString& Error);
	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error);
	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System);
}
