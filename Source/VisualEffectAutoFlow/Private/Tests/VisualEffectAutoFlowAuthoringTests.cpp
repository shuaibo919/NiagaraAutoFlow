#if WITH_DEV_AUTOMATION_TESTS && __has_include("NiagaraScriptAuthoringUtilities.h") && __has_include("NiagaraExternalSystemEditorUtilities.h")

#include "Misc/AutomationTest.h"
#include "Editor.h"
#include "VisualEffectAutoFlowToolset_Authoring.h"
#include "NiagaraScriptAuthoringUtilities.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "NiagaraGraph.h"
#include "NiagaraScript.h"
#include "NiagaraScriptSource.h"
#include "NiagaraSystem.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

namespace VisualEffectAutoFlowAuthoringTests
{
	static FNiagaraModuleAuthoringDefinition Definition()
	{
		FNiagaraModuleAuthoringDefinition Value;
		Value.AllowedUsages = { ENiagaraScriptUsage::ParticleUpdateScript };
		FNiagaraModuleAuthoringPin Velocity;
		Velocity.Name = TEXT("InVelocity"); Velocity.Type = TEXT("float3"); Velocity.Variable = TEXT("Particles.Velocity");
		FNiagaraModuleAuthoringPin Scale;
		Scale.Name = TEXT("Scale"); Scale.Variable = TEXT("Module.Scale"); Scale.DefaultValue = TEXT("0.5");
		FNiagaraModuleAuthoringPin Output;
		Output.Name = TEXT("OutVelocity"); Output.Type = TEXT("float3"); Output.Variable = TEXT("Particles.Velocity");
		FNiagaraModuleAuthoringPin Weight;
		Weight.Name = TEXT("OutWeight"); Weight.Variable = TEXT("Particles.AutoFlowWeight");
		Value.Inputs = { Velocity, Scale };
		Value.Outputs = { Output, Weight };
		Value.Hlsl = TEXT("float weight = Scale * 0.5;\nOutVelocity = InVelocity * weight;\nOutWeight = weight;");
		Value.Description = TEXT("Automation test: multiline HLSL and multiple outputs.");
		return Value;
	}

	static UNiagaraScript* Create(const FNiagaraModuleAuthoringDefinition& Value, FString& Error)
	{
		const FString Name = TEXT("NAFTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*(TEXT("/Temp/AutoFlowAuthoringTests/") + Name));
		return FNiagaraScriptAuthoringUtilities::CreateModuleScript(Package, *Name, Value, Error);
	}

	class FCheckRollback : public IAutomationLatentCommand
	{
	public:
		FCheckRollback(FAutomationTestBase* InTest, UVisualEffectAutoFlowAsyncAuthoringResult* InResult, UNiagaraScript* InScript, UNiagaraSystem* InSystem, FString InOriginal)
			: Test(InTest), Result(InResult), Script(InScript), System(InSystem), Original(MoveTemp(InOriginal)) {}
		virtual bool Update() override
		{
			if (Result->bIsComplete && !Result->Error.IsEmpty()) { Test->AddError(Result->Error); return true; }
			if (!Result->Value.Script)
			{
				if (FPlatformTime::Seconds() - Start > 300.0) { Test->AddError(TEXT("Rollback test timed out.")); return true; }
				return false;
			}
			if (!bTestingRollback)
			{
				Test->TestTrue(TEXT("Valid module passes context validation"), Result->Value.bValidated && Result->Value.bCompileSucceeded);
				if (System->GetEmitterHandles()[0].GetEmitterData()->SimTarget == ENiagaraSimTarget::GPUComputeSim)
				{
					Test->TestTrue(TEXT("GPU shaders were checked"), Result->Value.GPUComputeScriptsChecked > 0);
				}
				auto Broken = UVisualEffectAutoFlowToolset_Authoring::GetModuleScriptDefinition(Script.Get());
				if (Broken.Hlsl != Original) { Test->AddError(TEXT("Managed module adapter returned a different body.")); return true; }
				Broken.Hlsl = TEXT("OutVelocity = Unknown_AutoFlow_Symbol; OutWeight = 1.0;");
				Result.Reset(UVisualEffectAutoFlowToolset_Authoring::UpdateModuleScriptDefinition(Script.Get(), Broken, System.Get(), true, false));
				bTestingRollback = true;
				return false;
			}
			Test->TestFalse(TEXT("Bad HLSL did not pass"), Result->Value.bCompileSucceeded);
			Test->TestTrue(TEXT("Previous definition restored"), Result->Value.bRolledBack);
			Test->TestTrue(TEXT("Restored system recompiled"), Result->Value.bRollbackCompileSucceeded);
			FNiagaraModuleAuthoringDefinition Read;
			FString Error;
			Test->TestTrue(TEXT("Restored definition remains managed"), FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script.Get(), Read, Error));
			Test->TestEqual(TEXT("Original HLSL restored"), Read.Hlsl, Original);
			return true;
		}
	private:
		FAutomationTestBase* Test;
		TStrongObjectPtr<UVisualEffectAutoFlowAsyncAuthoringResult> Result;
		TStrongObjectPtr<UNiagaraScript> Script;
		TStrongObjectPtr<UNiagaraSystem> System;
		FString Original;
		double Start = FPlatformTime::Seconds();
		bool bTestingRollback = false;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringSchema, "VisualEffectAutoFlow.Authoring.ToolSchema", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringSchema::RunTest(const FString& Parameters)
{
	UClass* Authoring = UVisualEffectAutoFlowToolset_Authoring::StaticClass();
	for (const TCHAR* Name : {TEXT("CreateModuleScriptFromHlsl"), TEXT("GetModuleScriptDefinition"), TEXT("UpdateModuleScriptDefinition"), TEXT("ValidateModuleScript")})
	{
		TestNotNull(Name, Authoring->FindFunctionByName(FName(Name)));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringDefinition, "VisualEffectAutoFlow.Authoring.DefinitionValidation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringDefinition::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowAuthoringTests;
	FString Error;
	auto Value = Definition();
	TestTrue(TEXT("Valid multi-output definition"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	Value.Inputs[1].Name = Value.Inputs[0].Name;
	TestFalse(TEXT("Duplicate identifiers rejected"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	Value = Definition(); Value.Inputs[1].DefaultValue = TEXT("invalid_float");
	TestFalse(TEXT("Invalid default rejected"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	Value = Definition(); Value.Outputs[0].Variable = TEXT("Engine.Velocity");
	TestFalse(TEXT("Read-only namespace rejected"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	Value = Definition(); Value.AllowedUsages.Add(ENiagaraScriptUsage::SystemUpdateScript);
	TestFalse(TEXT("Mixed writable scopes rejected"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	Value = Definition(); Value.Outputs[0].Type = TEXT("float");
	TestFalse(TEXT("Inconsistent variable type rejected"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	Value = Definition(); Value.Inputs[0].Type = TEXT("DataInterface");
	TestFalse(TEXT("Unsupported type rejected"), FNiagaraScriptAuthoringUtilities::ValidateDefinition(Value, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringRoundtrip, "VisualEffectAutoFlow.Authoring.ManagedRoundtrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringRoundtrip::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowAuthoringTests;
	FString Error;
	auto Value = Definition();
	UNiagaraScript* Script = Create(Value, Error);
	if (!TestNotNull(*Error, Script)) { return false; }
	FNiagaraModuleAuthoringDefinition Read;
	TestTrue(*Error, FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Read, Error));
	TestEqual(TEXT("HLSL roundtrips"), Read.Hlsl, Value.Hlsl);
	TestEqual(TEXT("Multiple outputs preserved"), Read.Outputs.Num(), 2);
	TestEqual(TEXT("Default preserved"), Read.Inputs[1].DefaultValue, TEXT("0.5"));
	const auto Adapted = UVisualEffectAutoFlowToolset_Authoring::GetModuleScriptDefinition(Script);
	TestTrue(TEXT("Plugin definition preserves pin bindings, defaults, usage and description"),
		Adapted.Inputs.Num() == 2 && Adapted.Outputs.Num() == 2 && Adapted.Inputs[1].DefaultValue == Value.Inputs[1].DefaultValue
		&& Adapted.Outputs[1].Variable == Value.Outputs[1].Variable && Adapted.AllowedUsages == Value.AllowedUsages && Adapted.Description == Value.Description);
	Value.Hlsl = TEXT("OutVelocity = InVelocity;\nOutWeight = 1.0;");
	TestTrue(*Error, FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Script, Value, Error));
	TestTrue(*Error, FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Read, Error));
	TestEqual(TEXT("Update roundtrips"), Read.Hlsl, Value.Hlsl);
	UNiagaraScriptSourceBase* PreviousSource = Script->GetLatestSource();
	auto Invalid = Value; Invalid.Inputs[1].DefaultValue = TEXT("bad");
	TestFalse(TEXT("Invalid update rejected"), FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Script, Invalid, Error));
	TestEqual(TEXT("Rejected update preserves source"), Script->GetLatestSource(), PreviousSource);
	TestNull(TEXT("Existing object is never replaced"), FNiagaraScriptAuthoringUtilities::CreateModuleScript(Script->GetPackage(), Script->GetFName(), Value, Error));
	UNiagaraScript* Unmanaged = NewObject<UNiagaraScript>(GetTransientPackage());
	Unmanaged->Usage = ENiagaraScriptUsage::Module;
	TestFalse(TEXT("Unmanaged graph rejected"), FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Unmanaged, Value, Error));
	UEdGraph* Graph = CastChecked<UNiagaraScriptSource>(Script->GetLatestSource())->NodeGraph;
	Graph->RemoveNode(Graph->Nodes.Last());
	TestFalse(TEXT("External edits protected"), FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Script, Value, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringPersistence, "VisualEffectAutoFlow.Authoring.Persistence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringPersistence::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowAuthoringTests;
	FString Error;
	UNiagaraScript* Script = Create(Definition(), Error);
	if (!TestNotNull(*Error, Script)) { return false; }
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("VisualEffectAutoFlow/AuthoringTests");
	IFileManager::Get().MakeDirectory(*Directory, true);
	const FString Filename = Directory / (Script->GetName() + TEXT(".uasset"));
	FSavePackageArgs Args; Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("Save generated module"), UPackage::SavePackage(Script->GetPackage(), Script, *Filename, Args))) { return false; }
	const FName AssetName = Script->GetFName();
	UPackage* OldPackage = Script->GetPackage();
	const FString OriginalPackageName = OldPackage->GetName();
	OldPackage->Rename(*(OldPackage->GetName() + TEXT("_BeforeReload")), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
	// Saved is outside mounted content: retain the original long package name on explicit load.
	UPackage* Loaded = LoadPackage(CreatePackage(*OriginalPackageName), *Filename, LOAD_None);
	UNiagaraScript* Reloaded = Loaded ? FindObject<UNiagaraScript>(Loaded, *AssetName.ToString()) : nullptr;
	if (TestNotNull(TEXT("Reload module from disk"), Reloaded))
	{
		FNiagaraModuleAuthoringDefinition Read;
		TestTrue(*Error, FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Reloaded, Read, Error));
		TestEqual(TEXT("Reloaded HLSL intact"), Read.Hlsl, Definition().Hlsl);
	}
	if (Loaded) { ResetLoaders(Loaded); }
	IFileManager::Get().Delete(*Filename);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringUndo, "VisualEffectAutoFlow.Authoring.UndoRedo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringUndo::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowAuthoringTests;
	FString Error;
	const auto Original = Definition();
	UNiagaraScript* Script = Create(Original, Error);
	if (!TestNotNull(*Error, Script)) { return false; }
	auto Changed = Original;
	Changed.Hlsl = TEXT("OutVelocity = InVelocity; OutWeight = 1.0;");
	Changed.Description = TEXT("Updated description");
	if (!TestTrue(*Error, FNiagaraScriptAuthoringUtilities::UpdateModuleDefinition(Script, Changed, Error))) { return false; }
	TestTrue(TEXT("Undo update"), GEditor->UndoTransaction());
	FNiagaraModuleAuthoringDefinition Read;
	TestTrue(*Error, FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Read, Error));
	TestEqual(TEXT("Undo restores HLSL"), Read.Hlsl, Original.Hlsl);
	TestEqual(TEXT("Undo restores description"), Read.Description, Original.Description);
	TestTrue(TEXT("Redo update"), GEditor->RedoTransaction());
	TestTrue(*Error, FNiagaraScriptAuthoringUtilities::GetModuleDefinition(Script, Read, Error));
	TestEqual(TEXT("Redo restores HLSL"), Read.Hlsl, Changed.Hlsl);
	return true;
}

static bool RunAuthoringCompileTest(FAutomationTestBase& Test, bool bGPU)
{
	using namespace VisualEffectAutoFlowAuthoringTests;
	FString Error;
	auto Value = Definition();
	UNiagaraScript* Script = Create(Value, Error);
	if (!Test.TestNotNull(*Error, Script)) { return false; }
	UNiagaraSystem* Template = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Niagara/DefaultAssets/DefaultSystem.DefaultSystem"));
	UNiagaraEmitter* Emitter = LoadObject<UNiagaraEmitter>(nullptr, TEXT("/Niagara/DefaultAssets/Templates/Emitters/Minimal.Minimal"));
	if (!Test.TestNotNull(TEXT("System template"), Template) || !Test.TestNotNull(TEXT("Emitter template"), Emitter)) { return false; }
	UNiagaraSystem* System = DuplicateObject<UNiagaraSystem>(Template, GetTransientPackage());
	System->WaitForCompilationComplete(true, false);
	{
		FNiagaraExternalEditContext Context(System);
		FNiagaraExt_EmitterTopology Topology;
		UNiagaraExternalEditUtilities::AddEmitter(Emitter, TEXT("AuthoringTest"), Topology, Context);
		for (const FText& Message : Context.Errors) { Test.AddError(Message.ToString()); }
		if (Context.HasErrors()) { return false; }
	}
	System->WaitForCompilationComplete(true, false);
	if (bGPU)
	{
		System->GetEmitterHandles()[0].GetEmitterData()->SimTarget = ENiagaraSimTarget::GPUComputeSim;
		System->GetEmitterHandles()[0].GetInstance().Emitter->PostEditChange();
		System->RequestCompile(true);
		System->WaitForCompilationComplete(true, false);
	}
	{
		FNiagaraExternalEditContext Context(System);
		FNiagaraExt_StackItemReference Location(System, TEXT("AuthoringTest"), TEXT("ParticleUpdateScript"));
		FNiagaraExt_ModuleTopology Topology;
		UNiagaraExternalEditUtilities::AddModule(Location, Script, Topology, Context);
		for (const FText& Message : Context.Errors) { Test.AddError(Message.ToString()); }
		if (Context.HasErrors()) { return false; }
	}
	System->RequestCompile(true);
	System->WaitForCompilationComplete(true, false);
	TArray<FVisualEffectAutoFlowScriptSlot> Slots;
	UVisualEffectAutoFlowToolset::GatherScriptSlots(*System, Slots);
	for (const auto& Slot : Slots)
	{
		if (Slot.Script->GetUsage() == ENiagaraScriptUsage::EmitterSpawnScript || Slot.Script->GetUsage() == ENiagaraScriptUsage::EmitterUpdateScript) { continue; }
		if (bGPU && !Slot.EmitterName.IsEmpty() && Slot.Script->GetUsage() != ENiagaraScriptUsage::ParticleGPUComputeScript) { continue; }
		for (const auto& Event : Slot.Script->GetVMExecutableData().LastCompileEvents) { Test.AddInfo(Event.Message); }
		Test.TestTrue(*Slot.ScriptUsage, Slot.Script->DidScriptCompilationSucceed(Slot.Script->GetUsage() == ENiagaraScriptUsage::ParticleGPUComputeScript));
	}
	// A failed candidate must restore and recompile the last working graph, not just set an undo flag.
	Test.AddExpectedError(TEXT("Unknown_AutoFlow_Symbol"), EAutomationExpectedErrorFlags::Contains, 0);
	UVisualEffectAutoFlowAsyncAuthoringResult* Result = UVisualEffectAutoFlowToolset_Authoring::ValidateModuleScript(Script, System, false);
	FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FCheckRollback>(&Test, Result, Script, System, Value.Hlsl));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringCPU, "VisualEffectAutoFlow.Authoring.CPUCompileAndRollback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringCPU::RunTest(const FString& Parameters)
{
	return RunAuthoringCompileTest(*this, false);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFAuthoringGPU, "VisualEffectAutoFlow.Authoring.GPUCompileAndRollback", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNAFAuthoringGPU::RunTest(const FString& Parameters)
{
	return RunAuthoringCompileTest(*this, true);
}

#endif
