#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowMaterials
{
	// Game-thread snapshot of enabled renderer bindings and resident shader data. Never starts a compile.
	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System, const TArray<FString>* Preview = nullptr);
}
