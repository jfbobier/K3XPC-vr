#pragma once
struct PadState;
namespace k3vr {
struct Look { float right=0, up=0; bool active=false; };
Look consume(bool allow, bool vehicle);
Look predict();
bool pad(PadState&);
void center();
float eyeSpacingMM();
float hudScale();
}
