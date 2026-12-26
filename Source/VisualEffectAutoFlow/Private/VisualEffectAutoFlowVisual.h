#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraComponent;
class UTextureRenderTarget2D;

namespace VisualEffectAutoFlowVisual
{
	/** Keep one camera per paired run so a moving or resized effect never reframes its own comparison. */
	struct FCamera
	{
		FVector Location = FVector::ZeroVector;
		bool bInitialized = false;
	};

	/** Synchronous, outside the performance window. A recorded frame can still be invalid: check Out.valid. */
	bool CapturePair(UNiagaraComponent& A, UNiagaraComponent& B, UTextureRenderTarget2D* FluidA, UTextureRenderTarget2D* FluidB,
		const FString& OutputDirectory, int32 Tick, FJsonObject& Out, FString& Error, FCamera* Camera = nullptr);

	/** Matching 512x512 linear scene captures. Background is the same view with both sides hidden. */
	bool CompareReplay(const TArray<FLinearColor>& A, const TArray<FLinearColor>& B, const TArray<FLinearColor>& Background,
		const FString& OutputDirectory, int32 Tick, FJsonObject& Out, FString& Error);
}
