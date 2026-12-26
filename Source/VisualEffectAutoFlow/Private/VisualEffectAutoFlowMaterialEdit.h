#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UMaterial;
class UMaterialInterface;

namespace VisualEffectAutoFlowMaterialEdit
{
	/** Read-only graph snapshot. Supports standalone, unlit translucent and additive surface materials. */
	TSharedRef<FJsonObject> Describe(UMaterialInterface& Source);

	/** Syntax/limits only. BuildGraph also resolves actual expression IDs, pins and shader compilation. */
	bool ValidateGraph(const FJsonObject& Graph, FString& Error);
	/** Experiment only. Never modifies the source and always returns a transient copy. */
	UMaterial* BuildGraph(UMaterialInterface& Source, const FJsonObject& Graph, FString& Error, UObject* Outer);

	/** Supply only previously validated numeric HLSL assigning OutColor, with UV and ParticleColor inputs.
	 * The caller owns the returned subobject. Coverage mode ignores Hlsl and emits one unit per fragment. */
	UMaterial* Build(UMaterialInterface& Source, const FString& Hlsl, bool bCountCoverage, FString& Error, UObject* Outer);
	bool Verify(UMaterialInterface& Candidate, const FString& Hlsl, FString& Error);
}
