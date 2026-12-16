export module Core.VrSession;

import Core;

// Interface to an active OpenXR session. RendererVK implements it, Input consumes it, so neither links the other.
// Handles are opaque (void* / int64): Core carries no OpenXR types.
export class IVrSession
{
public:
    virtual ~IVrSession() = default;

    virtual void* xrInstance() const = 0;
    virtual void* xrSession() const = 0;
    virtual void* xrReferenceSpace() const = 0;     // LOCAL space; controller poses are located against it
    virtual int64 predictedDisplayTime() const = 0; // latest XR frame's predicted display time
};
