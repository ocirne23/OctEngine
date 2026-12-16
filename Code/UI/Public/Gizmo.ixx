export module UI.Gizmo;

import Core;
import Core.Camera;
import Core.Rect;
import Entity;

export enum class EGizmoMode : uint8
{
    Translate = 0,
    Rotate,
    Scale,
};

// The transform gizmo as UI consumes it. Implemented by Input's GizmoController (Input sits below UI).
export class IGizmo
{
public:

    virtual ~IGizmo() = default;

    // Follows `selected` at a constant apparent screen size within `viewport`. Called in the widget pass; draws with ImGui.
    virtual void update(const Camera& camera, const Rect& viewport, Entity* selected, double deltaSec) = 0;

    virtual void setMode(EGizmoMode mode) = 0;
    virtual EGizmoMode getMode() const = 0;

    virtual bool isVisible() const = 0;
    virtual bool isDragging() const = 0;
};
