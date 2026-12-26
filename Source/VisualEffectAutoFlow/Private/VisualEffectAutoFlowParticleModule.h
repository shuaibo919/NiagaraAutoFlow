#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowParticleModule
{
	void Describe(UNiagaraSystem& System, FJsonObject& Graph);
	bool Validate(const FJsonObject& Action, FString& Error);
	bool Execute(UNiagaraSystem& System, const FJsonObject& Action, bool bVerify, FString& Error);
}
