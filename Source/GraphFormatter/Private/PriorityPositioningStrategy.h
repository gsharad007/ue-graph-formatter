// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "FormatterGraph.h"
#include "IPositioningStrategy.h"

class FPriorityPositioningStrategy : public IPositioningStrategy
{
public:
	FPriorityPositioningStrategy(TArray<TArray<FFormatterNode*>>& InLayeredNodes, const FFormatterLayoutSettings& Settings);
};
