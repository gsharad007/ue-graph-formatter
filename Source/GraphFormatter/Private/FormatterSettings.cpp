// Copyright Unknown Worlds, Inc. All rights reserved.

#include "FormatterSettings.h"

#include "GraphFormattingStyle.h"

UFormatterSettings::UFormatterSettings() { GraphFormatter::FGraphFormattingStyle().ApplyTo(*this); }
