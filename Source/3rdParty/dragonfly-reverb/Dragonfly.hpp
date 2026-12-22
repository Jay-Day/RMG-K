/*
 * RMG-K: what the rest of the program sees of Dragonfly Reverb.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 3 of
 * the License, or any later version.
 */
#ifndef DRAGONFLY_HPP_INCLUDED
#define DRAGONFLY_HPP_INCLUDED

#include "AbstractDSP.hpp"
#include "hall/Params.hpp"

namespace Dragonfly {

// The caller deletes it. Samples in and out are floats, full scale 1.
AbstractDSP* createHall(double sampleRate);

}

#endif
