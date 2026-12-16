export module Settings.App;

import Core;

// The testbed controls (App's InputControls): the N/M test force emitter and the C player.
export struct AppControlsSettings
{
    // "Force/Emitter"
    float output = 1.0f;          // must exceed the iso threshold (0.15) or no bubble exists
    float reach = 4.0f;           // total extent: pos .. pos + dir * reach
    float focus = 0.5f;           // shape pinch: 0 = cone at the emitter, 0.5 = sphere, 1 = cone at the target
    int team = 0;
    float distribution = 0.5f;    // where the output density sits along the line (0 = emitter end)
    float width = 1.0f;           // lateral scale, reach untouched
    // "Network/Player"
    float playerMoveSpeed = 8.0f; // m/s (keep under Network/Validation "Max speed")
    float playerAccel = 60.0f;    // m/s^2
    float playerJumpSpeed = 6.85f;
    // "Player/Locomotion" (the local key C capsule, see Game:PlayerLocomotion)
    float walkClipSpeed = 1.6f;   // m/s the walk clip covers at playback rate 1
    float runClipSpeed = 4.5f;
    float bodyTurnRate = 20.0f;   // 1/s
    float legTurnSpeed = 450.0f;  // deg/s
    float maxHipTwist = 110.0f;   // deg
    float idleTurnAngle = 60.0f;  // deg
    float leanPerAccel = 1.2f;    // deg per m/s^2
    float maxLean = 12.0f;        // deg
};

export namespace Settings
{
    void registerAppControls(AppControlsSettings& s);
}
