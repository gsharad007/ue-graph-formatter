/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterGraph.h"
#include "FormatterSettings.generated.h"

UENUM()
enum class EGraphFormatterK2LayoutMode : uint8
{
	PreserveHumanLayout UMETA(DisplayName = "Preserve Human Layout"),
	FullReflow UMETA(DisplayName = "Canonical Reflow"),
};

UCLASS()
class GRAPHFORMATTER_API UFormatterSettings : public UObject
{
public:
	GENERATED_BODY()

	UFormatterSettings();

	UPROPERTY()
	EGraphFormatterPositioningAlgorithm PositioningAlgorithm;

	UPROPERTY()
	int32 CommentBorder;

	UPROPERTY()
	int32 HorizontalSpacing;

	UPROPERTY()
	int32 VerticalSpacing;

	UPROPERTY()
	bool bEnableBlueprintParameterGroup;

	UPROPERTY()
	FVector2D SpacingFactorOfParameterGroup;

	UPROPERTY()
	int32 MaxOrderingIterations;

	UPROPERTY()
	bool bEnableHybridGridSnap;

	UPROPERTY()
	int32 K2LayoutCellSize;

	UPROPERTY()
	int32 K2OrderingSweeps;

	UPROPERTY()
	int32 K2RoutingPlanningWorkBudget;

	UPROPERTY()
	int32 K2HorizontalSpacing;

	UPROPERTY()
	int32 K2CommentPadding;

	UPROPERTY()
	int32 K2ObstacleClearance;

	UPROPERTY()
	int32 K2RoutingChannelSpacing;

	UPROPERTY()
	int32 K2MaxGeneratedKnots;

	UPROPERTY()
	int32 K2LongDataWireRankThreshold;

	UPROPERTY()
	bool bRouteDataWires;
};
