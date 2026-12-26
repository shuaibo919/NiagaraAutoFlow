#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowStackGraph
{
	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System);
	bool Apply(UNiagaraSystem& System, const FJsonObject& Action, FString& Error);
	bool Verify(UNiagaraSystem& System, const FJsonObject& Action, FString& Error);
}
