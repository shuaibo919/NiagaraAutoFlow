#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowOptimizeProperties
{
	bool Validate(const FJsonObject& Action, FString& Error);
	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error);
	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System);
}
