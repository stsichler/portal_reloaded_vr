#pragma once

// Test aid (L4D2VR_TRACE_PORTALVIS=1): per portal and eye, whether the game drew the view through
// it in the main view, logged when that changes. Without the variable nothing is hooked.
namespace PortalVis
{
    // After MH_Initialize.
    void Install();

    // Before each eye is rendered: 0 left, 1 right, -1 another view (not logged). origin: where
    // the eye is rendered from (x, y, z).
    void SetEye(int eye, const float *origin);
}
