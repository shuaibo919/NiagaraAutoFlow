#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowRendererGraph
{
	/** Enabled, system-owned particle renderers and their compatible compiled attributes. */
	TSharedRef<FJsonObject> Describe(UNiagaraSystem& System);
	bool Apply(UNiagaraSystem& System, const FJsonObject& Action, FString& Error);
	bool Verify(UNiagaraSystem& System, const FJsonObject& Action, FString& Error);
}
