#include "VisualEffectAutoFlowToolset_Authoring.h"

#include "NiagaraScript.h"
#include "NiagaraSystem.h"

#if __has_include("NiagaraScriptAuthoringUtilities.h") && __has_include("NiagaraExternalSystemEditorUtilities.h")
#include "NiagaraScriptAuthoringUtilities.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/Ticker.h"
#include "JsonObjectConverter.h"
#include "Misc/PackageName.h"
#include "VisualEffectAutoFlowSettings.h"
#include "VisualEffectAutoFlowToolset_Compiled.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraEmitter.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualEffectAutoFlowToolset_Authoring)

#if __has_include("NiagaraScriptAuthoringUtilities.h") && __has_include("NiagaraExternalSystemEditorUtilities.h")
namespace VisualEffectAutoFlowAuthoring
{
	template<typename TOutput, typename TInput>
	static TOutput ConvertDefinition(const TInput& Source)
	{
		TOutput Output;
		Output.Hlsl = Source.Hlsl;
		Output.Description = Source.Description;
		Output.AllowedUsages = Source.AllowedUsages;
		auto CopyPins = [](const auto& Pins, auto& Destination)
		{
			Destination.Reserve(Pins.Num());
			for (const auto& Pin : Pins)
			{
				auto& NewPin = Destination.AddDefaulted_GetRef();
				NewPin.Name = Pin.Name;
				NewPin.Type = Pin.Type;
				NewPin.Variable = Pin.Variable;
				NewPin.DefaultValue = Pin.DefaultValue;
				NewPin.Description = Pin.Description;
			}
		};
		CopyPins(Source.Inputs, Output.Inputs);
		CopyPins(Source.Outputs, Output.Outputs);
		return Output;
	}

	static bool ReadDefinition(UNiagaraScript* Script, FVisualEffectAutoFlowModuleDefinition& Definition, FString& Error)
	{
		FNiagaraModuleAuthoringDefinition Native;
		if (!FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Native, Error)) { return false; }
		Definition = ConvertDefinition<FVisualEffectAutoFlowModuleDefinition>(Native);
		return true;
	}

	static TSet<TWeakObjectPtr<UNiagaraScript>> PendingScripts;

	static bool CheckContext(UNiagaraScript* Script, UNiagaraSystem* System, FString& Error, const FVisualEffectAutoFlowModuleDefinition* Candidate = nullptr)
	{
		if (!Script || !System) { Error = TEXT("Provide a module and a context system containing it."); return false; }
		if (PendingScripts.Contains(Script) || System->HasActiveCompilations() || System->HasOutstandingCompilationRequests(true))
		{
			Error = TEXT("The script or context system is busy; wait for its compilation to finish.");
			return false;
		}
		FNiagaraExternalEditContext Context(System);
		auto StackMatches = [&](const FNiagaraExt_ScriptStackTopology& Stack)
		{
			const int64 Usage = StaticEnum<ENiagaraScriptUsage>()->GetValueByName(Stack.ScriptName);
			const bool bAllowed = Usage != INDEX_NONE && (Candidate ? Candidate->AllowedUsages.Contains(static_cast<ENiagaraScriptUsage>(Usage)) :
				(Script->GetLatestScriptData()->ModuleUsageBitmask & (1 << Usage)) != 0);
			return bAllowed && Stack.Modules.ContainsByPredicate([Script](const FNiagaraExt_ModuleTopology& Module) { return Module.ModuleScript == Script && Module.Enabled; });
		};
		bool bReferenced = false;
		for (const TCHAR* Usage : { TEXT("SystemSpawnScript"), TEXT("SystemUpdateScript") })
		{
			FNiagaraExt_ScriptStackTopology Stack;
			UNiagaraExternalEditUtilities::GetScriptStackTopology(FNiagaraExt_StackItemReference(System, NAME_None, Usage), Stack, Context);
			bReferenced |= StackMatches(Stack);
		}
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (!Handle.GetIsEnabled() || !Handle.GetEmitterData()) { continue; }
			FNiagaraExt_EmitterTopology Topology;
			UNiagaraExternalEditUtilities::GetEmitterTopology(FNiagaraExt_StackItemReference(System, Handle.GetName()), Topology, Context);
			bReferenced |= StackMatches(Topology.EmitterSpawnScript) || StackMatches(Topology.EmitterUpdateScript) ||
				StackMatches(Topology.ParticleSpawnScript) || StackMatches(Topology.ParticleUpdateScript);
		}
		if (Context.HasErrors())
		{
			for (const FText& Message : Context.Errors) { Error += Message.ToString() + TEXT("\n"); }
			return false;
		}
		if (!bReferenced)
		{
			Error = TEXT("Context has no enabled use of this module in an allowed stack. AddModule first; an unrelated/disabled/incompatible use cannot validate it.");
			return false;
		}
		return true;
	}

	static bool SaveModule(UNiagaraScript* Script, FString& Error)
	{
		UPackage* Package = Script->GetPackage();
		FString Filename;
		if (Package == GetTransientPackage() || !FPackageName::TryConvertLongPackageNameToFilename(Package->GetName(), Filename, FPackageName::GetAssetPackageExtension()))
		{
			Error = TEXT("Cannot save a transient module or an unmapped package.");
			return false;
		}
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		if (!UPackage::SavePackage(Package, Script, *Filename, Args))
		{
			Error = TEXT("Module compiled, but saving its package failed.");
			return false;
		}
		return true;
	}

	static void BeginValidation(UVisualEffectAutoFlowAsyncAuthoringResult* Result, UNiagaraScript* Script, UNiagaraSystem* System,
		FVisualEffectAutoFlowAuthoringResult Value, bool bRollback, bool bSave)
	{
		PendingScripts.Add(Script);
		System->RequestCompile(true);
		FString ExpectedDefinition;
		FJsonObjectConverter::UStructToJsonObjectString(Value.Definition, ExpectedDefinition);
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[StrongResult = TStrongObjectPtr<UVisualEffectAutoFlowAsyncAuthoringResult>(Result),
			 StrongScript = TStrongObjectPtr<UNiagaraScript>(Script), StrongSystem = TStrongObjectPtr<UNiagaraSystem>(System),
			 Value = MoveTemp(Value), ExpectedDefinition = MoveTemp(ExpectedDefinition), bRollback, bSave,
			 bRestoring = false, StartTime = FPlatformTime::Seconds()](float) mutable -> bool
			{
				UNiagaraScript* LiveScript = StrongScript.Get();
				UNiagaraSystem* LiveSystem = StrongSystem.Get();
				LiveSystem->PollForCompilationComplete(/*bFlushRequestCompile*/ true);
				const bool bBusy = LiveSystem->HasOutstandingCompilationRequests(/*bIncludingGPUShaders*/ true);
				const bool bTimeout = bBusy && FPlatformTime::Seconds() - StartTime > GetDefault<UVisualEffectAutoFlowSettings>()->CompileWaitTimeoutSeconds;
				if (bBusy && !bTimeout) { return true; }
				FVisualEffectAutoFlowCompileResult Compile;
				if (bTimeout)
				{
					Value.Diagnostics.Add(TEXT("Timed out waiting for VM/GPU compilation; no save performed."));
				}
				else
				{
					Compile = UVisualEffectAutoFlowToolset_Compiled::EvaluateCompilation(*LiveSystem);
					Value.Diagnostics.Append(MoveTemp(Compile.Diagnostics));
				}
				bool bSuccess = Compile.bReady;

				FVisualEffectAutoFlowModuleDefinition Current;
				FString Error;
				FString CurrentDefinition;
				const bool bManaged = ReadDefinition(LiveScript, Current, Error);
				if (bManaged) { FJsonObjectConverter::UStructToJsonObjectString(Current, CurrentDefinition); }
				const bool bUnchanged = bManaged && CurrentDefinition == ExpectedDefinition;
				if (!bUnchanged)
				{
					bSuccess = false;
					Value.Diagnostics.Add(TEXT("Module changed while validation was running; refusing automatic save or rollback."));
				}
				if (bRestoring)
				{
					Value.bRollbackCompileSucceeded = bSuccess;
				}
				else
				{
					Value.bValidated = (Compile.bReady || Compile.bHasErrors) && bUnchanged;
					Value.bCompileSucceeded = bSuccess;
					Value.GPUComputeScriptsChecked = Compile.NumCheckedGpuScripts;
					if (!bSuccess && bRollback && bUnchanged && !bBusy)
					{
						if (FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(LiveScript,
							ConvertDefinition<FNiagaraModuleAuthoringDefinition>(Value.PreviousDefinition), Error))
						{
							Value.bRolledBack = true;
							Value.Definition = Value.PreviousDefinition;
							FJsonObjectConverter::UStructToJsonObjectString(Value.Definition, ExpectedDefinition);
							bRestoring = true;
							StartTime = FPlatformTime::Seconds();
							LiveSystem->RequestCompile(true);
							return true;
						}
						Value.Diagnostics.Add(TEXT("Rollback failed: ") + Error);
					}
					else if (bTimeout && bRollback) { Value.Diagnostics.Add(TEXT("Compilation is still busy; previous definition is returned for explicit recovery after it finishes.")); }
					if (bSuccess && bSave)
					{
						Value.bSaved = SaveModule(LiveScript, Error);
						if (!Value.bSaved) { Value.Diagnostics.Add(Error); }
					}
				}
				PendingScripts.Remove(LiveScript);
				StrongResult->SetValue(Value);
				return false;
			}));
	}
}

FVisualEffectAutoFlowAuthoringResult UVisualEffectAutoFlowToolset_Authoring::CreateModuleScriptFromHlsl(const FString& AssetName, const FString& AssetPath, const FVisualEffectAutoFlowModuleDefinition& Definition)
{
	FVisualEffectAutoFlowAuthoringResult Result;
	FString ErrorText;
	const auto Native = VisualEffectAutoFlowAuthoring::ConvertDefinition<FNiagaraModuleAuthoringDefinition>(Definition);
	if (!FNiagaraScriptAuthoringUtilities::ValidateDefinition(Native, ErrorText)) { Error(ErrorText); return Result; }
	const FString PackageName = AssetPath / AssetName;
	FText Reason;
	if (!AssetPath.StartsWith(TEXT("/Game/")) || AssetName.IsEmpty() || AssetName.Contains(TEXT("/")) || AssetName.Contains(TEXT(".")) ||
		!FPackageName::IsValidLongPackageName(PackageName, false, &Reason) || FPackageName::DoesPackageExist(PackageName) || FindPackage(nullptr, *PackageName))
	{
		Error(TEXT("Use a new asset/package below /Game/. Existing packages are never overwritten. ") + Reason.ToString());
		return Result;
	}
	UPackage* Package = CreatePackage(*PackageName);
	Result.Script = FNiagaraScriptAuthoringUtilities::CreateModuleScript(Package, *AssetName, Native, ErrorText);
	if (!Result.Script) { Error(ErrorText); return Result; }
	FAssetRegistryModule::AssetCreated(Result.Script);
	Result.Definition = Definition;
	Result.Diagnostics.Add(TEXT("Created in memory, not compiled or saved. Add it to a system and call ValidateModuleScript; CPU and GPU compatibility depend on the actual contexts tested."));
	return Result;
}

FVisualEffectAutoFlowModuleDefinition UVisualEffectAutoFlowToolset_Authoring::GetModuleScriptDefinition(UNiagaraScript* Script)
{
	FVisualEffectAutoFlowModuleDefinition Definition;
	FString ErrorText;
	if (!VisualEffectAutoFlowAuthoring::ReadDefinition(Script, Definition, ErrorText)) { Error(ErrorText); }
	return Definition;
}

UVisualEffectAutoFlowAsyncAuthoringResult* UVisualEffectAutoFlowToolset_Authoring::UpdateModuleScriptDefinition(UNiagaraScript* Script,
	const FVisualEffectAutoFlowModuleDefinition& Definition, UNiagaraSystem* ValidationSystem, bool bRollbackOnFailure, bool bSaveOnSuccess)
{
	using namespace VisualEffectAutoFlowAuthoring;
	UVisualEffectAutoFlowAsyncAuthoringResult* Result = NewObject<UVisualEffectAutoFlowAsyncAuthoringResult>();
	FVisualEffectAutoFlowAuthoringResult Value;
	FString ErrorText;
	if (PendingScripts.Contains(Script) || (!ValidationSystem && bSaveOnSuccess))
	{
		Result->SetError(TEXT("Module is busy, or saving was requested without a validation context."));
		return Result;
	}
	if ((ValidationSystem && !CheckContext(Script, ValidationSystem, ErrorText, &Definition)) ||
		!ReadDefinition(Script, Value.PreviousDefinition, ErrorText) ||
		!FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Script, ConvertDefinition<FNiagaraModuleAuthoringDefinition>(Definition), ErrorText))
	{
		Result->SetError(ErrorText);
		return Result;
	}
	Value.Script = Script;
	Value.Definition = Definition;
	if (!ValidationSystem)
	{
		Value.Diagnostics.Add(TEXT("Updated in memory only. No compile validation, rollback-on-compile-failure or save was performed; PreviousDefinition can restore this update."));
		Result->SetValue(Value);
	}
	else { BeginValidation(Result, Script, ValidationSystem, MoveTemp(Value), bRollbackOnFailure, bSaveOnSuccess); }
	return Result;
}

UVisualEffectAutoFlowAsyncAuthoringResult* UVisualEffectAutoFlowToolset_Authoring::ValidateModuleScript(UNiagaraScript* Script, UNiagaraSystem* ValidationSystem, bool bSaveOnSuccess)
{
	UVisualEffectAutoFlowAsyncAuthoringResult* Result = NewObject<UVisualEffectAutoFlowAsyncAuthoringResult>();
	FVisualEffectAutoFlowAuthoringResult Value;
	FString ErrorText;
	if (!VisualEffectAutoFlowAuthoring::ReadDefinition(Script, Value.Definition, ErrorText) ||
		!VisualEffectAutoFlowAuthoring::CheckContext(Script, ValidationSystem, ErrorText))
	{
		Result->SetError(ErrorText);
		return Result;
	}
	Value.Script = Script;
	VisualEffectAutoFlowAuthoring::BeginValidation(Result, Script, ValidationSystem, MoveTemp(Value), false, bSaveOnSuccess);
	return Result;
}
#else
namespace VisualEffectAutoFlowAuthoring
{
	static const TCHAR* MissingBridge = TEXT("Managed module authoring is unavailable. This NiagaraEditor build lacks the authoring bridge or external editing API.");

	static UVisualEffectAutoFlowAsyncAuthoringResult* Unavailable()
	{
		auto* Result = NewObject<UVisualEffectAutoFlowAsyncAuthoringResult>();
		Result->SetError(MissingBridge);
		return Result;
	}
}

FVisualEffectAutoFlowAuthoringResult UVisualEffectAutoFlowToolset_Authoring::CreateModuleScriptFromHlsl(const FString&, const FString&, const FVisualEffectAutoFlowModuleDefinition&)
{
	FVisualEffectAutoFlowAuthoringResult Result;
	Result.Diagnostics.Add(VisualEffectAutoFlowAuthoring::MissingBridge);
	Error(VisualEffectAutoFlowAuthoring::MissingBridge);
	return Result;
}

FVisualEffectAutoFlowModuleDefinition UVisualEffectAutoFlowToolset_Authoring::GetModuleScriptDefinition(UNiagaraScript*)
{
	Error(VisualEffectAutoFlowAuthoring::MissingBridge);
	return {};
}

UVisualEffectAutoFlowAsyncAuthoringResult* UVisualEffectAutoFlowToolset_Authoring::UpdateModuleScriptDefinition(UNiagaraScript*,
	const FVisualEffectAutoFlowModuleDefinition&, UNiagaraSystem*, bool, bool)
{
	return VisualEffectAutoFlowAuthoring::Unavailable();
}

UVisualEffectAutoFlowAsyncAuthoringResult* UVisualEffectAutoFlowToolset_Authoring::ValidateModuleScript(UNiagaraScript*, UNiagaraSystem*, bool)
{
	return VisualEffectAutoFlowAuthoring::Unavailable();
}
#endif
