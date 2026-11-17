#pragma once
#include "t5/mesh.h"

namespace t5 {
// Hooks mesh updates to the screen (toasts for new messages).
void mesh_attach(Mesh& m);
// Opens Mesh: setup when no radio is set, otherwise the channel chat.
void mesh_show(Mesh& m);
}  // namespace t5
