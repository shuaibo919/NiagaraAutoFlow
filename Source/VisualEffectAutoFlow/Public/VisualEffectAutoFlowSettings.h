#pragma once

#include "Engine/DeveloperSettings.h"

#include "VisualEffectAutoFlowSettings.generated.h"

UCLASS(config = VisualEffectAutoFlow, defaultconfig, meta = (DisplayName = "Visual Effect AutoFlow"))
class UVisualEffectAutoFlowSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	UPROPERTY(config, EditAnywhere, Category = "Compile", meta = (ClampMin = "1"))
	float CompileWaitTimeoutSeconds = 120.0f;

	/** Full Effect Type object paths offered for assignment. No shared preset is ever edited. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> ApprovedEffectTypes;

	/** Systems approved for visual reduction. Both the system and module must be listed. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> EditableScalarSystems;

	/** Exact module script object paths, e.g. a reviewed Spawn Rate module. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> EditableScalarModules;

	/** Optional narrower scope. If set, only these exact DescribePatchTargets scalar IDs may change. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> EditableScalarTargetIds;

	/** Full paths allowed to receive reviewed stack edits, particle modules and renderer bindings. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> EditableGraphSystems;

	/** Only these saved Systems may receive an optimized local HLSL copy. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> EditableHlslSystems;

	/** Full paths of module assets allowed as sources for a local HLSL copy, including single Custom HLSL modules. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy")
	TArray<FString> EditableHlslModules;

	/** Smallest allowed fraction of the original positive local float. */
	UPROPERTY(config, EditAnywhere, Category = "Patch Policy", meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float MinScalarRatio = 0.5f;

	/** Minimum relative P95 gain, in percent. Both relative and absolute thresholds must be exceeded. */
	UPROPERTY(config, EditAnywhere, Category = "Comparison", meta = (ClampMin = "0", ClampMax = "100"))
	double MinP95GainPercent = 5.0;

	/** Minimum absolute P95 gain in milliseconds. */
	UPROPERTY(config, EditAnywhere, Category = "Comparison", meta = (ClampMin = "0"))
	double MinP95GainMs = 0.05;

	/** Estimated measurement noise in milliseconds. Calibrate on the target device with unchanged runs. */
	UPROPERTY(config, EditAnywhere, Category = "Comparison", meta = (ClampMin = "0"))
	double TimingNoiseMs = 0.01;

	/** Largest normalized visual error tolerated at any sampled tick before requiring visual review. */
	UPROPERTY(config, EditAnywhere, Category = "Comparison", meta = (ClampMin = "0"))
	double MaxVisualError = 0.03;

	/** Largest absolute change in visible area as a fraction of all pixels (0.01 is one percentage point). */
	UPROPERTY(config, EditAnywhere, Category = "Comparison", meta = (ClampMin = "0", ClampMax = "1"))
	double MaxCoverageDelta = 0.01;

	/** Characters per page when reading HLSL / VM assembly. */
	UPROPERTY(config, EditAnywhere, Category = "Compile", meta = (ClampMin = "1000"))
	int32 DefaultSourcePageChars = 20000;

	/** CPU emitters pre-allocating more particles than this are flagged as GPU candidates. */
	UPROPERTY(config, EditAnywhere, Category = "Audit", meta = (ClampMin = "1"))
	int32 CpuParticleCountThreshold = 1000;

	UPROPERTY(config, EditAnywhere, Category = "Audit", meta = (ClampMin = "1"))
	int32 MaxBytesPerParticle = 128;

	UPROPERTY(config, EditAnywhere, Category = "Audit", meta = (ClampMin = "0"))
	float MaxWarmupSeconds = 2.0f;

	/** Spawn-count scale at or above this at the lowest effect quality is flagged. */
	UPROPERTY(config, EditAnywhere, Category = "Audit", meta = (ClampMin = "0"))
	float LowQualityMaxSpawnCountScale = 0.5f;

	UPROPERTY(config, EditAnywhere, Category = "Audit", meta = (ClampMin = "1"))
	int32 MaxSimStageIterations = 8;

	/** Assets loaded and audited per editor tick in batch audits. */
	UPROPERTY(config, EditAnywhere, Category = "Audit", meta = (ClampMin = "1"))
	int32 BatchAssetsPerTick = 4;

	/** Relative paths resolve against the project Saved directory. */
	UPROPERTY(config, EditAnywhere, Category = "Audit")
	FString ReportDirectory = TEXT("VisualEffectAutoFlow");
};
