#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UNiagaraSystem;

namespace VisualEffectAutoFlowReplay
{
	// Only created in the disposable -AutoFlowBatch editor process.
	struct FConfig
	{
		TSharedPtr<FJsonObject> Json;
		FString Map, Revision;
		int32 Instances = 1, Frames = 0;
		double Spacing = 0, Fov = 0;
		FVector Origin, Camera, End, LookAt;

		bool Load(const FString& Path, FString& Error);
		FVector Position(int32 Index) const;
	};

	struct FSession;
	TSharedPtr<FSession> Begin(const FConfig& Config, UNiagaraSystem& A, UNiagaraSystem& B, FJsonObject& Report, const FString& Directory);
	/** One fixed simulation step plus three ordered views. False once all evidence has been written. */
	bool Step(FSession& Session);
}
