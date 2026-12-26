#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UParticleSystem;

namespace VisualEffectAutoFlowCascade
{
	/** Paired, synchronous LOD 0 component ticks in isolated editor preview worlds. */
	bool Measure(UParticleSystem& Source, UParticleSystem& Candidate, int32 Frames, FJsonObject& Result, FString& Error);
}
