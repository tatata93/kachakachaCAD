#pragma once

#include "V2ExtrudeDock.h"
#include "V2ParameterDock.h"

namespace v2ui {
// Keep the four independent outputs in sync across preview and commit paths.
inline void ApplyExtrudeOutputs(kachakacha::v2::app::ExtrudeChoice& choice,
    const kachakacha::v2::app::ExtrudeOutputs& output)
{
    choice.makePart = output.body;
    choice.makeStartProfileWire = output.startWire;
    choice.makeEndProfileWire = output.endWire;
    choice.makeSideBoundaryWires = output.sideWires;
}
inline double ExtrudeInputDistance(const V2ParameterDock& numbers,
    const V2ExtrudeDock& tool, bool live)
{
    return live ? tool.DistanceMm() : kachakacha::v2::app::ParameterValueOf(
        numbers.Values(), kachakacha::v2::app::ParameterId::ExtrudeLengthMm);
}

// The distance field and handle stay signed. Resolve that sign once at the
// boundary to a kernel request. Hidden distances must not flip a target search.
inline void ResolveSignedDistance(kachakacha::v2::app::ExtrudeChoice& choice)
{
    if (kachakacha::v2::app::ExtentUsesDistance(choice.extent) && choice.distanceMm < 0.) {
        choice.distanceMm = -choice.distanceMm;
        choice.reversed = !choice.reversed;
    }
}

// Surface, end-cap and contact builders take the actual vector. Their input
// direction already contains the state of the reverse button.
inline void ResolveSignedVector(kachakacha::v2::app::ExtrudeChoice& choice)
{
    ResolveSignedDistance(choice);
    if (choice.reversed) {
        choice.customDirection = choice.customDirection * -1.;
        choice.reversed = false;
    }
}
}
