#include "VisualEffectAutoFlowReviewPanel.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

#include "Brushes/SlateDynamicImageBrush.h"
#include "Dom/JsonObject.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "VisualEffectAutoFlowEvaluation.h"
#include "VisualEffectAutoFlowPatchList.h"
#include "VisualEffectAutoFlowReviewStore.h"
#include "VisualEffectAutoFlowToolset_Patches.h"
#include "Rendering/SlateRenderer.h"
#include "Serialization/JsonSerializer.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

namespace VisualEffectAutoFlowReviewPanel
{
	using FReviewItem = TSharedPtr<FJsonObject>;
	using FSteps = TArray<TSharedPtr<FJsonValue>>;
	using FTools = UVisualEffectAutoFlowToolset_Patches;

	static FText Title()
	{
		return FText::FromString(TEXT("Visual Effect AutoFlow · 候选评审"));
	}

	static FReply Notice(const FString& Message)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Message), Title());
		return FReply::Handled();
	}

	static TSharedRef<STextBlock> Paragraph(const FString& Content)
	{
		return SNew(STextBlock).Text(FText::FromString(Content)).AutoWrapText(true)
			.WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping);
	}

	static TSharedRef<SButton> ActionButton(const TCHAR* Label, const TCHAR* Hint, FOnClicked OnClick, bool bAvailable = true)
	{
		return SNew(SButton).Text(FText::FromString(Label)).ToolTipText(FText::FromString(Hint))
			.ContentPadding(FMargin(10, 4)).IsEnabled(bAvailable).OnClicked(OnClick);
	}

	static FReply ShowFolder(const FString& ReviewId)
	{
		const FString Path = VisualEffectAutoFlowReviewStore::Directory(ReviewId);
		if (Path.IsEmpty() || !IFileManager::Get().DirectoryExists(*Path)) { return Notice(TEXT("评审目录已不存在，请刷新列表。")); }
		FPlatformProcess::ExploreFolder(*FPaths::ConvertRelativePathToFull(Path));
		return FReply::Handled();
	}

	// Preview the transformation using the same dependency rules as the replay service.
	static FReply EditStep(const FString& ReviewId, const FString& Action, const FString& StepId, const FString& Before)
	{
		FString Patch, Revised, Changes, Error;
		if (!VisualEffectAutoFlowReviewStore::Read(ReviewId, Patch, Error)
			|| !VisualEffectAutoFlowPatchList::Edit(Patch, Action, StepId, Before, Revised, Changes, Error))
		{
			return Notice(TEXT("无法重放。请检查候选文件和步骤依赖顺序。\n\n") + Error);
		}
		if (Action == TEXT("Remove"))
		{
			FReviewItem ChangeSet;
			TArray<FString> Invalidated, Order;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Changes), ChangeSet) || !ChangeSet
				|| !ChangeSet->TryGetStringArrayField(TEXT("invalidatedIds"), Invalidated)
				|| !ChangeSet->TryGetStringArrayField(TEXT("order"), Order))
			{
				return Notice(TEXT("无法确认删除影响，已取消重放。"));
			}
			FString Prompt = FString::Printf(TEXT("移除步骤 %s。"), *StepId);
			if (!Invalidated.IsEmpty())
			{
				Prompt += TEXT("\n以下直接或间接依赖会失效并一同移除\n") + FString::Join(Invalidated, TEXT("、"));
			}
			if (Order.IsEmpty()) { return Notice(Prompt + TEXT("\n没有剩余步骤可供重放，已保留原候选。")); }
			Prompt += FString::Printf(TEXT("\n\n重放剩余 %d 步并生成新候选？原候选会保留。"), Order.Num());
			if (FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No, FText::FromString(Prompt), Title()) != EAppReturnType::Yes)
			{
				return FReply::Handled();
			}
		}
		FTools::ReviseFromPanel(ReviewId, Action, StepId, Before);
		return FReply::Handled();
	}

	static FString DescribeStep(const FJsonObject& Step, const FString& Op, const FJsonObject& Result)
	{
		const FJsonObject& Expected = *Step.GetObjectField(TEXT("expect"));
		FString Details;
		if (Op == TEXT("OptimizeHlsl"))
		{
			FString Mode;
			if (Step.TryGetStringField(TEXT("mode"), Mode) && Mode == TEXT("Algorithm"))
			{
				Details = TEXT("Agent 算法提案    ");
			}
			Details += Expected.GetStringField(TEXT("modulePath")) + TEXT("\n在评审目录中对照 before.hlsl 与 candidate.hlsl。");
		}
		else if (Op == TEXT("OptimizeGraph"))
		{
			Details = TEXT("Niagara 图改写，保留原材质。");
		}
		else if (Op == TEXT("AssignEffectType"))
		{
			const FString Previous = Expected.GetStringField(TEXT("value"));
			Details = FString::Printf(TEXT("原值    %s\n新值    %s"), Previous.IsEmpty() ? TEXT("未指定") : *Previous, *Step.GetStringField(TEXT("value")));
		}
		else
		{
			Details = FString::Printf(TEXT("%s   /   %s   /   %s\n局部浮点值    %.9g  →  %.9g\n目标    %s"),
				*Result.GetStringField(TEXT("emitter")), *FPackageName::ObjectPathToObjectName(Result.GetStringField(TEXT("modulePath"))),
				*Result.GetStringField(TEXT("input")), Result.GetNumberField(TEXT("before")),
				Result.GetNumberField(TEXT("after")), *Step.GetStringField(TEXT("targetId")));
		}
		const TArray<TSharedPtr<FJsonValue>>* Actions = nullptr;
		if (Step.TryGetArrayField(TEXT("niagaraGraph"), Actions))
		{
			for (const auto& Value : *Actions)
			{
				FString Json;
				FJsonSerializer::Serialize(Value->AsObject().ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
				Details += TEXT("\n") + Json;
			}
		}
		FString Reason;
		if (Step.TryGetStringField(TEXT("reason"), Reason)) { Details += TEXT("\n原因    ") + Reason; }
		if (Step.TryGetStringField(TEXT("check"), Reason)) { Details += TEXT("\n验收要点与风险    ") + Reason; }
		if (Result.TryGetStringField(TEXT("warnings"), Reason)) { Details += TEXT("\n警告    ") + Reason; }
		TArray<FString> Dependencies;
		Step.TryGetStringArrayField(TEXT("dependsOn"), Dependencies);
		Details += TEXT("\n依赖    ") + (Dependencies.IsEmpty() ? FString(TEXT("无")) : FString::Join(Dependencies, TEXT("、")));
		return Details;
	}

	static TSharedRef<SWidget> StepCard(const FString& ReviewId, const FSteps& Steps, int32 Index, const FJsonObject& Result)
	{
		const auto& Step = Steps[Index]->AsObject();
		const FString Id = Step->GetStringField(TEXT("id"));
		const FString Op = Step->GetStringField(TEXT("op"));
		const auto IdAt = [&Steps](int32 Position)
		{
			return Steps.IsValidIndex(Position) ? Steps[Position]->AsObject()->GetStringField(TEXT("id")) : FString();
		};
		// Moving down one means inserting before the step two places ahead, or at the end.
		const auto Move = [&ReviewId, &Id](const TCHAR* Label, FString Destination, bool bCanMove)
		{
			return ActionButton(Label, TEXT("按新顺序重放并生成候选。所有依赖必须排在当前步骤之前。"),
				FOnClicked::CreateLambda([ReviewId, Id, Destination]() { return EditStep(ReviewId, TEXT("MoveBefore"), Id, Destination); }), bCanMove);
		};
		return SNew(SBorder).Padding(10)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
				[ Paragraph(FString::Printf(TEXT("%02d   %s   ·   %s"), Index + 1, *Id, *Op)) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(2, 0) [ Move(TEXT("上移"), IdAt(Index - 1), Index > 0) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(2, 0) [ Move(TEXT("下移"), IdAt(Index + 2), Index + 1 < Steps.Num()) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
				[
					ActionButton(TEXT("移除并重放"), TEXT("先检查依赖影响。至少要保留一个步骤。"),
						FOnClicked::CreateLambda([ReviewId, Id]() { return EditStep(ReviewId, TEXT("Remove"), Id, FString()); }), Steps.Num() > 1)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0) [ Paragraph(DescribeStep(*Step, Op, Result)) ]
		];
	}

	static FString DecisionLabel(const FString& Decision)
	{
		if (Decision == TEXT("RecommendReview")) { return TEXT("建议进入人工评审"); }
		if (Decision == TEXT("NoBenefit")) { return TEXT("收益不足"); }
		if (Decision == TEXT("Regression")) { return TEXT("性能回退"); }
		if (Decision == TEXT("VisualReview")) { return TEXT("需要人工核对表现"); }
		return TEXT("证据不足");
	}

	static FString Metric(const FJsonObject& Data, const TCHAR* Key, const TCHAR* Unit, double Scale = 1.0)
	{
		double Number;
		if (!Data.HasTypedField<EJson::Number>(Key) || !Data.TryGetNumberField(Key, Number) || !FMath::IsFinite(Number)) { return TEXT("未测"); }
		return FString::Printf(TEXT("%.4f%s"), Number * Scale, Unit);
	}

	static FString StageTiming(const FJsonObject& Report, const TCHAR* Variant)
	{
		const TSharedPtr<FJsonObject>* Side = nullptr;
		const TSharedPtr<FJsonObject>* Stage = nullptr;
		const TSharedPtr<FJsonObject>* Samples = nullptr;
		if (!Report.TryGetObjectField(Variant, Side) || !(*Side)->TryGetObjectField(TEXT("stage"), Stage)
			|| !(*Stage)->TryGetObjectField(TEXT("gpuFrameMs"), Samples)) { return TEXT("未测"); }
		return Metric(**Samples, TEXT("p95"), TEXT(" ms"));
	}

	static bool IsRunFolder(const FString& ReviewId, const FString& Directory)
	{
		const FString Root = VisualEffectAutoFlowReviewStore::Directory(ReviewId);
		if (Root.IsEmpty() || Directory.IsEmpty() || !FPaths::IsUnderDirectory(Directory, Root)
			|| !IFileManager::Get().DirectoryExists(*Directory)) { return false; }
		for (FString Part = Directory; !Part.IsEmpty();)
		{
			if (FPlatformFileManager::Get().GetPlatformFile().IsSymlink(*Part) == ESymlinkResult::Symlink) { return false; }
			const FString Parent = FPaths::GetPath(Part);
			if (Part == Parent) { break; }
			Part = Parent;
		}
		return true;
	}

	static TSharedRef<SWidget> GeneratedImage(const FString& Directory, const FJsonObject& Sample,
		const TCHAR* Field, const FString& Leaf)
	{
		// Only load a generated leaf under this run. A report cannot redirect Slate to another file.
		const FString Path = Directory / Leaf;
		FString Reported;
		if (!Sample.TryGetStringField(Field, Reported) || !Reported.Equals(Leaf, ESearchCase::CaseSensitive)
			|| Path.Len() >= NAME_SIZE || FPlatformFileManager::Get().GetPlatformFile().IsSymlink(*Path) == ESymlinkResult::Symlink)
		{
			return Paragraph(TEXT("无可用图像"));
		}
		const int64 Bytes = IFileManager::Get().FileSize(*Path);
		if (Bytes <= 0 || Bytes > 8 * 1024 * 1024) { return Paragraph(TEXT("图像文件异常")); }
		const FName TextureName(*Path);
		const FIntPoint Size = FSlateApplication::Get().GetRenderer()->GenerateDynamicImageResource(TextureName);
		if (Size.X <= 0 || Size.Y <= 0) { return Paragraph(TEXT("无法读取图像")); }
		// The attribute owns the brush for the lifetime of this frame only.
		const auto Brush = MakeShared<FSlateDynamicImageBrush>(TextureName, FVector2D(Size.X, Size.Y));
		return SNew(SScaleBox).Stretch(EStretch::ScaleToFit)
		[
			SNew(SImage).Image_Lambda([Brush]() -> const FSlateBrush* { return &Brush.Get(); })
		];
	}

	static void DisplayFrame(const TSharedRef<SBox>& View, const FString& Directory, const FJsonObject& Sample, int32 Tick)
	{
		View->SetContent(SNullWidget::NullWidget);
		const auto Columns = SNew(SHorizontalBox);
		FString Kind;
		const bool bReplay = Sample.TryGetStringField(TEXT("kind"), Kind) && Kind == TEXT("SceneReplay");
		auto Add = [&](const TCHAR* Label, const TCHAR* Field, const TCHAR* Prefix)
		{
			const FString Leaf = FString::Printf(TEXT("%s%s_%04d.png"), bReplay ? TEXT("replay_") : TEXT(""), Prefix, Tick);
			Columns->AddSlot().FillWidth(1).Padding(2, 0)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 4)
				[ SNew(STextBlock).Text(FText::FromString(Label)) ]
				+ SVerticalBox::Slot().AutoHeight()
				[ SNew(SBox).HeightOverride(158) [ GeneratedImage(Directory, Sample, Field, Leaf) ] ]
			];
		};
		Add(TEXT("原版 A"), TEXT("baselinePng"), TEXT("baseline"));
		Add(TEXT("候选 B"), TEXT("candidatePng"), TEXT("candidate"));
		Add(TEXT("差异 ×4"), TEXT("diffPng"), TEXT("diff"));
		bool bValid = false;
		Sample.TryGetBoolField(TEXT("valid"), bValid);
		FString Caption = FString::Printf(TEXT("第 %d 帧     "), Tick);
		Caption += bValid ? FString::Printf(TEXT("归一化误差 %s     覆盖率差 %s"), *Metric(Sample, TEXT("normalizedError"), TEXT("%"), 100),
			*Metric(Sample, TEXT("coverageDelta"), TEXT(" 个百分点"), 100)) : FString(TEXT("样本无效，需人工核查"));
		View->SetContent(SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight() [ Columns ]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 4) [ Paragraph(Caption) ]);
	}

	static void AddComparison(const TSharedRef<SScrollBox>& Details, const FString& ReviewId)
	{
		FString Directory;
		const FReviewItem Report = VisualEffectAutoFlowEvaluation::Latest(ReviewId, Directory);
		if (!Report || !IsRunFolder(ReviewId, Directory))
		{
			Details->AddSlot().Padding(0, 6) [ Paragraph(TEXT("暂无有效的 A/B 结果。关闭该特效的其他预览后，运行 A/B。")) ];
			return;
		}
		const auto Card = SNew(SVerticalBox);
		Details->AddSlot().Padding(0, 6) [ SNew(SBorder).Padding(10) [ Card ] ];
		auto Line = [&Card](const FString& Text)
		{
			Card->AddSlot().AutoHeight().Padding(0, 2) [ Paragraph(Text) ];
		};

		FString Mode, Decision, Issue;
		bool bFullCoverage = false, bRetainForArtist = false;
		int32 Frames = 0;
		Report->TryGetStringField(TEXT("mode"), Mode);
		Report->TryGetNumberField(TEXT("frames"), Frames);
		Report->TryGetBoolField(TEXT("fullCoverage"), bFullCoverage);
		const TSharedPtr<FJsonObject>* Screening = nullptr;
		if (Report->TryGetObjectField(TEXT("screening"), Screening))
		{
			(*Screening)->TryGetStringField(TEXT("decision"), Decision);
			(*Screening)->TryGetBoolField(TEXT("retainForArtist"), bRetainForArtist);
		}
		const bool bGPU = Mode == TEXT("GpuStage") || Mode == TEXT("GpuParticles");
		const TSharedPtr<FJsonObject>* Replay = nullptr;
		Report->TryGetObjectField(TEXT("replay"), Replay);
		const FString Summary = Replay ? FString::Printf(TEXT("仅模拟初筛    ·    %s    ·    场景结果另列"), *DecisionLabel(Decision))
			: bRetainForArtist ? FString(TEXT("保留候选    ·    待 VFX Artist 验收"))
			: FString::Printf(TEXT("A/B 初筛    ·    %s"), *DecisionLabel(Decision));
		Card->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[ SNew(STextBlock).Text(FText::FromString(Summary)).Font(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 11)).AutoWrapText(true) ]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				ActionButton(TEXT("对照目录"), TEXT("查看本次报告与关键帧原图"), FOnClicked::CreateLambda([ReviewId, Directory]()
				{
					if (!IsRunFolder(ReviewId, Directory)) { return Notice(TEXT("无法打开本次对照目录。")); }
					FPlatformProcess::ExploreFolder(*Directory);
					return FReply::Handled();
				}))
			]
		];
		FString Review;
		if (Screening && (*Screening)->TryGetStringField(TEXT("artistReview"), Review)) { Line(Review); }
		Line(FString::Printf(TEXT("%s    ·    每组目标 %d 帧    ·    %s"), bGPU ? TEXT("GPU 模拟总耗时") : TEXT("CPU 模拟 GT（含并行工作）"),
			Frames, bFullCoverage ? TEXT("采样完整") : TEXT("采样不完整")));
		if (Screening)
		{
			const FJsonObject& Data = **Screening;
			double Saved = 0;
			if (Data.HasTypedField<EJson::Number>(TEXT("savedMs")) && Data.TryGetNumberField(TEXT("savedMs"), Saved))
			{
				const double Sign = Saved < 0 ? -1.0 : 1.0;
				Line(FString::Printf(TEXT("P95    %s  →  %s      %s %s（%s）"), *Metric(Data, TEXT("baselineP95Ms"), TEXT(" ms")),
					*Metric(Data, TEXT("candidateP95Ms"), TEXT(" ms")), Saved < 0 ? TEXT("增加") : TEXT("节省"),
					*Metric(Data, TEXT("savedMs"), TEXT(" ms"), Sign), *Metric(Data, TEXT("savedPercent"), TEXT("%"), Sign)));
			}
			else { Line(TEXT("主指标 P95 无法比较。")); }
			bool bStageComparable = true;
			Report->TryGetBoolField(TEXT("stageComparable"), bStageComparable);
			if (bGPU && bStageComparable)
			{
				Line(FString::Printf(TEXT("目标阶段 P95    %s  →  %s"), *StageTiming(*Report, TEXT("baseline")), *StageTiming(*Report, TEXT("candidate"))));
			}
			if (Data.HasTypedField<EJson::Number>(TEXT("maxDistributionError")))
			{
				Line(FString::Printf(TEXT("最大分布差异 %s    亮度变化 %s    重心偏移 %s    色彩分布差异 %s"),
					*Metric(Data, TEXT("maxDistributionError"), TEXT("%"), 100), *Metric(Data, TEXT("maxEnergyDelta"), TEXT("%"), 100),
					*Metric(Data, TEXT("maxCentroidShift"), TEXT("%"), 100), *Metric(Data, TEXT("maxColorDelta"), TEXT("%"), 100)));
			}
			Line(FString::Printf(TEXT("最大归一化误差 %s     最大覆盖率差 %s"), *Metric(Data, TEXT("maxVisualError"), TEXT("%"), 100),
				*Metric(Data, TEXT("maxCoverageDelta"), TEXT(" 个百分点"), 100)));
			TArray<FString> Reasons;
			if (Data.TryGetStringArrayField(TEXT("reasons"), Reasons)) { for (const FString& Reason : Reasons) { Line(Reason); } }
		}
		for (const TCHAR* Field : { TEXT("error"), TEXT("visualError") })
		{
			if (Report->TryGetStringField(Field, Issue) && !Issue.IsEmpty()) { Line(Issue); }
		}
		Line(Mode == TEXT("GpuStage") ? TEXT("图像显示模拟场密度。差异还包括深度和速度，最终材质表现需复核。")
			: TEXT("图像来自固定视角下的独立特效。实际场景中的遮挡、剔除和极限视角需复核。"));
		Line(TEXT("未验证实战整帧耗时和内存预算。采纳前仍需人工评审。"));

		auto ShowFrames = [&](const FJsonObject& Capture, const TCHAR* LabelPrefix)
		{
			const FSteps* Samples = nullptr;
			if (!Capture.TryGetArrayField(TEXT("visualSamples"), Samples) || Samples->IsEmpty()) { return; }
			const auto Buttons = SNew(SHorizontalBox);
			const auto View = SNew(SBox);
			Card->AddSlot().AutoHeight().Padding(0, 5) [ Buttons ];
			Card->AddSlot().AutoHeight() [ View ];
			int32 Shown = 0;
			for (const auto& Entry : *Samples)
			{
				if (!Entry || Entry->Type != EJson::Object) { continue; }
				const auto Sample = Entry->AsObject();
				int32 Tick;
				if (!Sample || !Sample->TryGetNumberField(TEXT("tick"), Tick) || Tick < 0) { continue; }
				const FString Label = FString::Printf(TEXT("%s %d"), LabelPrefix, Tick);
				Buttons->AddSlot().AutoWidth().Padding(0, 0, 6, 0)
				[
					ActionButton(*Label, TEXT("对照此帧的原版、候选及差异"), FOnClicked::CreateLambda([View, Directory, ReviewId, Sample, Tick]()
					{
						if (!IsRunFolder(ReviewId, Directory)) { return Notice(TEXT("无法访问关键帧目录。")); }
						DisplayFrame(View, Directory, *Sample, Tick);
						return FReply::Handled();
					}))
				];
				if (Shown == 0) { DisplayFrame(View, Directory, *Sample, Tick); }
				if (++Shown == 3) { break; }
			}
		};
		ShowFrames(*Report, TEXT("独立帧"));
		const TSharedPtr<FJsonObject>* Experiment = nullptr;
		if (Report->TryGetObjectField(TEXT("materialExperiment"), Experiment))
		{
			bool bClean = false;
			(*Experiment)->TryGetBoolField(TEXT("rolledBack"), bClean);
			Line(bClean ? TEXT("材质实验已回退。交付版本保留原材质，实验收益仅供与材质负责人讨论。")
				: TEXT("原材质核对失败，请勿采用。"));
			Line((*Experiment)->GetStringField(TEXT("path")));
			const TSharedPtr<FJsonObject>* Trial = nullptr;
			if ((*Experiment)->TryGetObjectField(TEXT("replay"), Trial))
			{
				for (const TCHAR* Key : {TEXT("baseline"), TEXT("candidate")})
				{
					const TSharedPtr<FJsonObject>* Arm = nullptr;
					const TSharedPtr<FJsonObject>* Timing = nullptr;
					if ((*Trial)->TryGetObjectField(Key, Arm) && (*Arm)->TryGetObjectField(TEXT("sceneGpuMs"), Timing))
					{
						Line(FString(FCString::Strcmp(Key, TEXT("baseline")) == 0 ? TEXT("原材质") : TEXT("实验材质"))
							+ TEXT("    场景 GPU P95  ") + Metric(**Timing, TEXT("p95"), TEXT(" ms")));
					}
				}
			}
			if ((*Experiment)->TryGetStringField(TEXT("error"), Issue) && !Issue.IsEmpty()) { Line(Issue); }
		}
		if (Replay)
		{
			const auto& Data = **Replay;
			const TSharedPtr<FJsonObject>* Config = nullptr;
			FString Map;
			int32 Count = 0;
			if (Data.TryGetObjectField(TEXT("config"), Config))
			{
				(*Config)->TryGetStringField(TEXT("map"), Map);
				(*Config)->TryGetNumberField(TEXT("instances"), Count);
			}
			Line(FString::Printf(TEXT("场景回放    %s    ·    %d 实例"), *Map, Count));
			const TSharedPtr<FJsonObject>* Motion = nullptr;
			if (Data.TryGetObjectField(TEXT("motion"), Motion) && Motion && Motion->IsValid())
			{
				FString Actor;
				int32 Applied = 0;
				bool bComplete = false;
				(*Motion)->TryGetStringField(TEXT("actor"), Actor);
				(*Motion)->TryGetNumberField(TEXT("appliedFrames"), Applied);
				(*Motion)->TryGetBoolField(TEXT("complete"), bComplete);
				Line(FString::Printf(TEXT("动态遮挡物    %s    ·    %d 帧    ·    %s"), *Actor, Applied,
					bComplete ? TEXT("轨迹完整") : TEXT("轨迹不完整")));
			}
			auto Describe = [&](const TCHAR* Key, const TCHAR* Name)
			{
				const TSharedPtr<FJsonObject>* Side = nullptr;
				const TSharedPtr<FJsonObject>* Stats = nullptr;
				if (!Data.TryGetObjectField(Key, Side)) { return; }
				FString Text(Name);
				if ((*Side)->TryGetObjectField(TEXT("sceneGpuMs"), Stats))
				{
					Text += TEXT("    GPU P95  ") + Metric(**Stats, TEXT("p95"), TEXT(" ms"));
				}
				bool bMeasured = false;
				if ((*Side)->TryGetObjectField(TEXT("overdraw"), Stats)
					&& (*Stats)->TryGetBoolField(TEXT("available"), bMeasured) && bMeasured)
				{
					Text += TEXT("    跨组重叠率  ") + Metric(**Stats, TEXT("overlapRatio"), TEXT("%"), 100.0);
				}
				Line(Text);
				const TSharedPtr<FJsonObject>* Window = nullptr;
				if ((*Side)->TryGetObjectField(TEXT("passGpuMs"), Stats)
					&& (*Stats)->TryGetObjectField(TEXT("translucencyWindow"), Window))
				{
					Line(FString(Name) + TEXT("    透明阶段窗口 P95  ") + Metric(**Window, TEXT("p95"), TEXT(" ms")));
				}
				if ((*Side)->TryGetObjectField(TEXT("drawGpu"), Stats) && (*Stats)->HasField(TEXT("totalMs")))
				{
					Line(FString(Name) + TEXT("    独立末帧 Draw 合计  ") + Metric(**Stats, TEXT("totalMs"), TEXT(" ms")));
				}
			};
			Describe(TEXT("baseline"), TEXT("原版"));
			Describe(TEXT("candidate"), TEXT("候选"));
			Describe(TEXT("background"), TEXT("背景"));
			Line(TEXT("场景捕获与模拟分别计时。上方中间帧跨组重叠率不含组内叠绘。"));
			for (const TCHAR* Key : {TEXT("error"), TEXT("visualError")})
			{
				if (Data.TryGetStringField(Key, Issue) && !Issue.IsEmpty()) { Line(Issue); }
			}
			ShowFrames(Data, TEXT("场景帧"));
			const auto Maps = SNew(SHorizontalBox);
			bool bHasRaster = false;
			auto Heatmap = [&](const TCHAR* Key, const TCHAR* Name, const TCHAR* Leaf)
			{
				const TSharedPtr<FJsonObject>* Side = nullptr;
				const TSharedPtr<FJsonObject>* Stats = nullptr;
				if (!Data.TryGetObjectField(Key, Side) || !Side->IsValid() || !(*Side)->TryGetObjectField(TEXT("rasterOverdraw"), Stats)
					|| !Stats->IsValid()) { return; }
				bHasRaster = true;
				const auto Column = SNew(SVerticalBox);
				Maps->AddSlot().FillWidth(1).Padding(2, 4) [ Column ];
				const FJsonObject& Raster = **Stats;
				bool bAvailable = false;
				if (!Raster.TryGetBoolField(TEXT("available"), bAvailable) || !bAvailable)
				{
					FString Reason;
					Raster.TryGetStringField(TEXT("reason"), Reason);
					Column->AddSlot().AutoHeight() [ Paragraph(FString(Name) + TEXT("    未采集    ") + Reason) ];
					return;
				}
				double Fragments = 0, Peak = 0;
				if (Raster.TryGetNumberField(TEXT("fragments"), Fragments) && Raster.TryGetNumberField(TEXT("peakLayers"), Peak))
				{
					Column->AddSlot().AutoHeight()
					[ Paragraph(FString::Printf(TEXT("%s    %.0f 片元    平均 %s    峰值 %.0f 层"), Name, Fragments,
						*Metric(Raster, TEXT("meanLayers"), TEXT(" 层")), Peak)) ];
				}
				Column->AddSlot().AutoHeight()
				[ SNew(SBox).HeightOverride(180) [ GeneratedImage(Directory, Raster, TEXT("heatmapPng"), Leaf) ] ];
			};
			Heatmap(TEXT("baseline"), TEXT("原版"), TEXT("raster_baseline.png"));
			Heatmap(TEXT("candidate"), TEXT("候选"), TEXT("raster_candidate.png"));
			if (bHasRaster)
			{
				Line(TEXT("末帧几何 Overdraw    ·    深度测试后片元计数包含组内重叠和完全透明区域，不能换算成像素着色器执行次数。"));
				Card->AddSlot().AutoHeight() [ Maps ];
				Line(TEXT("黑 0    蓝 1    绿 2–3    黄 4–7    橙 8–15    红 16 层及以上"));
			}
		}
	}

	static TSharedRef<SWidget> DetailsFor(const FReviewItem& Item)
	{
		const FString ReviewId = Item->GetStringField(TEXT("reviewId"));
		const FString ParentId = Item->GetStringField(TEXT("parentReviewId"));
		const auto Details = SNew(SScrollBox);
		FString Heading = Item->GetStringField(TEXT("asset")) + TEXT("\n候选    ") + ReviewId;
		if (!ParentId.IsEmpty()) { Heading += TEXT("\n来源    ") + ParentId; }
		Details->AddSlot().Padding(0, 6) [ Paragraph(Heading) ];
		Details->AddSlot().Padding(0, 4) [ Paragraph(Item->GetStringField(TEXT("summary"))) ];
		const FString ReviewRoot = VisualEffectAutoFlowReviewStore::Directory(ReviewId);
		if (!ReviewRoot.IsEmpty() && IFileManager::Get().FileSize(*(ReviewRoot / TEXT("material.json"))) > 0)
		{
			Details->AddSlot().Padding(0, 4)
			[ Paragraph(TEXT("旧版材质候选仅供查阅，已禁止转正。请重新生成保留原材质的候选。")) ];
		}

		FString Patch, Error;
		FReviewItem Document;
		const FSteps* Steps = nullptr;
		const FSteps Results = VisualEffectAutoFlowReviewStore::StepResults(ReviewId);
		const bool bReadable = VisualEffectAutoFlowReviewStore::Read(ReviewId, Patch, Error)
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Patch), Document) && Document
			&& Document->TryGetArrayField(TEXT("operations"), Steps) && !Steps->IsEmpty()
			&& Steps->Num() == Results.Num() && !Results.ContainsByPredicate([](const auto& Entry) { return !Entry || Entry->Type != EJson::Object; });
		if (bReadable)
		{
			AddComparison(Details, ReviewId);
			for (int32 Index = 0; Index < Steps->Num(); ++Index)
			{
				Details->AddSlot().Padding(0, 5) [ StepCard(ReviewId, *Steps, Index, *Results[Index]->AsObject()) ];
			}
		}
		else { Details->AddSlot().Padding(0, 8) [ Paragraph(TEXT("无法读取步骤，请检查评审文件。\n") + Error) ]; }

		return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
			[
				ActionButton(TEXT("运行 A/B"), TEXT("对原版与该候选做隔离采样。完成后刷新列表查看结果。"), FOnClicked::CreateLambda([ReviewId]()
				{
					FTools::EvaluateFromPanel(ReviewId);
					return FReply::Handled();
				}), bReadable)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				ActionButton(TEXT("打开独立候选"), TEXT("打开保存的候选副本"), FOnClicked::CreateLambda([ReviewId]()
				{
					FTools::OpenStoredReview(ReviewId);
					return FReply::Handled();
				}), bReadable)
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0)
			[
				ActionButton(TEXT("原样重放"), TEXT("重新验证并生成新候选"), FOnClicked::CreateLambda([ReviewId]()
				{
					FTools::ReviseFromPanel(ReviewId, TEXT("Validate"), FString(), FString());
					return FReply::Handled();
				}), bReadable)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[ ActionButton(TEXT("评审目录"), TEXT("查看报告和补丁文件"), FOnClicked::CreateLambda([ReviewId]() { return ShowFolder(ReviewId); })) ]
		]
		+ SVerticalBox::Slot().FillHeight(1) [ Details ];
	}

	class SReviewBrowser final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SReviewBrowser) {}
		SLATE_END_ARGS()

		void Construct(const FArguments&)
		{
			ChildSlot.Padding(12)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
					[ Paragraph(TEXT("重放只生成独立候选，原资产与历史候选保持不变。完成后刷新列表查看结果。")) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ SNew(SButton).Text(FText::FromString(TEXT("刷新列表"))).OnClicked(this, &SReviewBrowser::Reload) ]
				]
				+ SVerticalBox::Slot().FillHeight(1)
				[
					SNew(SSplitter)
					+ SSplitter::Slot().Value(0.35f)
					[
						SAssignNew(ReviewList, SListView<FReviewItem>)
						.ListItemsSource(&Reviews)
						.SelectionMode(ESelectionMode::Single)
						.ClearSelectionOnClick(false)
						.OnGenerateRow(this, &SReviewBrowser::MakeReviewRow)
						.OnSelectionChanged(this, &SReviewBrowser::SelectReview)
					]
					+ SSplitter::Slot().Value(0.65f)
					[ SAssignNew(DetailsBox, SBox).Padding(10, 0, 0, 0) ]
				]
			];
			Reload();
		}

		FReply Reload()
		{
			const auto Selected = ReviewList->GetSelectedItems();
			const FString PreviousId = Selected.IsEmpty() ? FString() : Selected[0]->GetStringField(TEXT("reviewId"));
			ReviewList->ClearSelection();
			Reviews = VisualEffectAutoFlowReviewStore::List();
			ReviewList->RequestListRefresh();
			if (Reviews.IsEmpty())
			{
				DetailsBox->SetContent(Paragraph(TEXT("暂无已完成的评审。成功生成候选后，请刷新列表。")));
			}
			else
			{
				const auto* Previous = Reviews.FindByPredicate([&PreviousId](const FReviewItem& Item)
				{
					return Item->GetStringField(TEXT("reviewId")) == PreviousId;
				});
				const auto& Selection = Previous ? *Previous : Reviews[0];
				ReviewList->SetSelection(Selection);
				ReviewList->RequestScrollIntoView(Selection);
			}
			return FReply::Handled();
		}

	private:
		TSharedRef<ITableRow> MakeReviewRow(FReviewItem Item, const TSharedRef<STableViewBase>& OwnerTable)
		{
			const FString AssetPath = Item->GetStringField(TEXT("asset"));
			const FString Created = Item->GetStringField(TEXT("createdUtc")).Left(19).Replace(TEXT("T"), TEXT(" "));
			const FString Description = FString::Printf(TEXT("%s UTC    ·    %d 步"), *Created, Item->GetIntegerField(TEXT("stepCount")));
			return SNew(STableRow<FReviewItem>, OwnerTable).Padding(FMargin(8, 6))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10))
					.Text(FText::FromString(FPackageName::ObjectPathToObjectName(AssetPath)))
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
				[
					SNew(STextBlock).Text(FText::FromString(AssetPath)).ToolTipText(FText::FromString(AssetPath))
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
				+ SVerticalBox::Slot().AutoHeight()
				[ SNew(STextBlock).Text(FText::FromString(Description)).ColorAndOpacity(FSlateColor::UseSubduedForeground()) ]
			];
		}

		void SelectReview(FReviewItem Item, ESelectInfo::Type)
		{
			DetailsBox->SetContent(SNullWidget::NullWidget);
			if (Item) { DetailsBox->SetContent(DetailsFor(Item)); }
		}

		TArray<FReviewItem> Reviews;
		TSharedPtr<SListView<FReviewItem>> ReviewList;
		TSharedPtr<SBox> DetailsBox;
	};

	void Open()
	{
		static TWeakPtr<SWindow> LastWindow;
		static TWeakPtr<SReviewBrowser> LastBrowser;
		if (const TSharedPtr<SWindow> Existing = LastWindow.Pin())
		{
			if (const TSharedPtr<SReviewBrowser> PreviousBrowser = LastBrowser.Pin()) { PreviousBrowser->Reload(); }
			Existing->BringToFront(true);
			return;
		}
		const auto Browser = SNew(SReviewBrowser);
		const auto Window = SNew(SWindow).Title(Title()).ClientSize(FVector2D(1060, 640))
			.MinWidth(780).MinHeight(400) [ Browser ];
		LastBrowser = Browser;
		LastWindow = Window;
		FSlateApplication::Get().AddWindow(Window);
	}
}
