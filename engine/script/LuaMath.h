#pragma once

// Included in front of every source of Lua: its math functions, and ^, are those that give the same result everywhere.
#include <math.h>
#include <stdlib.h>

#include "engine/core/Calc.h"

#define sin orange::calc::sin
#define cos orange::calc::cos
#define tan orange::calc::tan
#define asin orange::calc::asin
#define acos orange::calc::acos
#define atan2 orange::calc::atan2
#define exp orange::calc::exp
#define log orange::calc::log
#define log2 orange::calc::log2
#define log10 orange::calc::log10
#define pow orange::calc::pow
