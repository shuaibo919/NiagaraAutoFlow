#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;
class UNiagaraNodeCustomHlsl;

namespace VisualEffectAutoFlowStatic
{
	FString Body(const UNiagaraNodeCustomHlsl& Node);
	TSharedPtr<FJsonObject> Run(UNiagaraSystem* System, FString& Error, bool bIncludeCustomSource = false);
	TSharedRef<FJsonObject> Compare(const FString& Hlsl, const FString& Baseline);
}
