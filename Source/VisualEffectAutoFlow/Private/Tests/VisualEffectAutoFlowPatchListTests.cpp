#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "VisualEffectAutoFlowPatchList.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNAFPhase3PatchList, "VisualEffectAutoFlow.Phase3.PatchList",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNAFPhase3PatchList::RunTest(const FString& Parameters)
{
	using namespace VisualEffectAutoFlowPatchList;
	const FString Description = TEXT(R"({"schema":1,"asset":"/Game/FX.NS","baseRevision":"base","dependencyRevision":"guard","policy":"decorative","targets":[]})");
	const FString A = TEXT(R"({"op":"SetLocalScalar","targetId":"rate","expect":{"mode":"Local","type":"float","value":100},"value":80,"evidence":["sample"],"check":"P95","allowed":true,"minValue":50})");
	const FString B = TEXT(R"({"id":"B","op":"AssignEffectType","targetId":"effectType","expect":{"value":""},"value":"/Game/Type.Type","dependsOn":["A"]})");
	const FString C = TEXT(R"({"id":"C","op":"SetLocalScalar","targetId":"size","expect":{"mode":"Local","type":"float","value":10},"value":7,"dependsOn":["B"]})");
	const FString Hlsl = TEXT(R"({"id":"shader","op":"OptimizeHlsl","targetId":"node","expect":{"modulePath":"M","moduleRevision":"r","nodeGuid":"n","emitterHandleId":"e","usageId":"u","hlsl":"x=1;"},"value":"x=2;","reason":"test"})");
	FString Patch, Changes, Error, Result;
	if (!Edit(Description, TEXT("Validate"), {}, {}, Patch, Changes, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("Validate preserves the guard and canonicalizes an empty list"), Patch.Contains(TEXT("dependencyRevision")) && Patch.Contains(TEXT("\"operations\":[]")));
	TestFalse(TEXT("Empty list cannot run"), ValidateForRun(Patch, Result, Error));
	const FString Empty = Patch;
	auto Apply = [&](const FString& Action, const FString& Id, const FString& Operation)
	{
		FString Next;
		if (!Edit(Patch, Action, Id, Operation, Next, Changes, Error)) { AddError(Error); return false; }
		Patch = MoveTemp(Next);
		return true;
	};
	if (!Apply(TEXT("Append"), TEXT("A"), A) || !Apply(TEXT("Append"), {}, B) || !Apply(TEXT("Append"), {}, C)
		|| !Apply(TEXT("Append"), TEXT("a"), A.Replace(TEXT("rate"), TEXT("count")))) { return false; }
	TestTrue(TEXT("Case-sensitive ids and complete chain accepted"), ValidateForRun(Patch, Result, Error));
	TestTrue(TEXT("Descriptive metadata and old guard stripped, evidence retained"),
		!Patch.Contains(TEXT("allowed")) && !Patch.Contains(TEXT("minValue")) && !Patch.Contains(TEXT("dependencyRevision"))
		&& Patch.Contains(TEXT("evidence")) && Patch.Contains(TEXT("policy")) && Patch.Contains(TEXT("check")));
	TestFalse(TEXT("Forward dependency rejected"), Edit(Patch, TEXT("MoveBefore"), TEXT("C"), TEXT("A"), Result, Changes, Error));
	TestTrue(TEXT("Failed edit publishes neither document"), Result.IsEmpty() && Changes.IsEmpty());
	TestFalse(TEXT("Duplicate target rejected"), Edit(Patch, TEXT("Append"), TEXT("D"), A, Result, Changes, Error));
	TestFalse(TEXT("Replace cannot rename a step"), Edit(Patch, TEXT("Replace"), TEXT("A"), B, Result, Changes, Error));
	TestFalse(TEXT("HLSL must remain isolated"), Edit(Patch, TEXT("Append"), {}, Hlsl, Result, Changes, Error));
	if (!Apply(TEXT("MoveBefore"), TEXT("a"), TEXT("A")) || !Apply(TEXT("Replace"), TEXT("A"), A.Replace(TEXT("80"), TEXT("75")))
		|| !Apply(TEXT("Remove"), TEXT("A"), {})) { return false; }
	TestTrue(TEXT("Only unrelated lowercase step survives"), Changes.Contains(TEXT("\"order\":[\"a\"]"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("Both dependent steps are identified"), Changes.Contains(TEXT("\"invalidatedIds\":[\"B\",\"C\"]"))
		&& Changes.Contains(TEXT("\"removedIds\":[\"A\",\"B\",\"C\"]")));
	if (!Apply(TEXT("Remove"), TEXT("a"), {})) { return false; }
	TestFalse(TEXT("Last step can be removed"), ValidateForRun(Patch, Result, Error));
	TestTrue(TEXT("Isolated HLSL survives canonicalization"), Edit(Empty, TEXT("Append"), {}, Hlsl, Result, Changes, Error)
		&& Result.Contains(TEXT("reason")) && ValidateForRun(Result, Patch, Error));
	return true;
}

#endif
