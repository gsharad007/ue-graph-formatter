/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterSettings.h"

#include "GraphFormattingStyle.h"

UFormatterSettings::UFormatterSettings() { GraphFormatter::FGraphFormattingStyle().ApplyTo(*this); }
