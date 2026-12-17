// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "FormatterGraph.h"
#include "IPositioningStrategy.h"

class FEvenlyPlaceStrategy : public IPositioningStrategy
{
	FFormatterLayoutSettings Settings;

	FBox2D PlaceNodeInLayer(TArray<FFormatterNode*>& Layer, const FBox2D& PreBound) const;

public:
	FEvenlyPlaceStrategy(TArray<TArray<FFormatterNode*>>& InLayeredNodes, const FFormatterLayoutSettings& InSettings);
};
